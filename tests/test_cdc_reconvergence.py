"""Check post-synchronizer bit paths and pre-synchronizer logic via the CDC CLI."""
import csv
import hashlib
import itertools
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()


class Reconvergence(unittest.TestCase):
    def run_cdc(self, body, *args, extended=True, extra="", sgdc=""):
        rtl = extra + """
module top(input logic clk_a, clk_b, clk_c, rst_n, d, e, sel, inout wire io, output logic q, r);
""" + body + """
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            cmd = [BINARY, "cdc", "--top", "top", "top.sv", "--strict",
                   "--format", "json", "-o", "out", "-q", *args]
            if extended:
                cmd += ["--extended-checks"]
            if sgdc:
                Path(tmp, "clocks.sgdc").write_text(sgdc)
                cmd += ["--sgdc", "clocks.sgdc"]
            proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, timeout=300)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode,
                             report["summary"]["violations"] + report["summary"]["cautions"])
            return sorted((c for c in report["crossings"] if c["rule"].startswith("Ac_cdc")),
                          key=lambda c: c["dest"])

    @staticmethod
    def pair(sink, clock="clk_a", second="s2"):
        return f"""
logic s1,s2,a1,a2,b1,b2,delay;
always_ff @(posedge clk_a) s1 <= d;
always_ff @(posedge {clock}) s2 <= e;
always_ff @(posedge clk_b) begin
  a1 <= s1;
  a2 <= a1;
  b1 <= {second};
  b2 <= b1;
  r <= b2;
end
{sink}
"""

    @staticmethod
    def held(answer):
        """A source that keeps src from its request until the answer has come and gone."""
        return f"""
logic src, valid=0, v1=0, v2=0, v3=0, back=0, a1=0, a2=0, a3=0;
always_ff @(posedge clk_b) back<={answer};
always_ff @(posedge clk_a) begin
    a1<=back; a2<=a1; a3<=a2;
    if(a3) valid<=0;
    else if(e && !valid) begin valid<=1; src<=d; end
end
"""

    shared = """clock -name clk_a -domain A -period 11 -tag A
clock -name clk_b -domain D -period 10 -tag B
clock -name clk_c -domain D -period 10 -tag C
"""
    separate = shared + "sg_clock_group -asynchronous -group1 B -group2 C\n"

    def test_receiver_reads_its_actual_driver(self):
        for signal, actual, alias in (("w", "qa", "wire w; assign w=x;"),
                                      ("x", "~qa", ""), ("x", "1'b0", "")):
            leaf = f"""
module receive(input c, x, output logic y);
  {alias}
  always_ff @(posedge c) y<={signal};
endmodule
"""
            for launch, decoy in (("clk_a", "clk_b"), ("clk_b", "clk_a")):
                for shadow in (signal, "unrelated"):
                    body = f"""
logic qa, {shadow};
always_ff @(posedge {launch}) qa<=d;
always_ff @(posedge {decoy}) {shadow}<=e;
assign r={shadow};
receive u(clk_b,{actual},q);
"""
                    for extended in (False, True):
                        with self.subTest(actual=actual, launch=launch, shadow=shadow, extended=extended):
                            rows = self.run_cdc(body, extra=leaf, extended=extended)
                            pairs = [(c["source"], c["dest"]) for c in rows if c["rule"] == "Ac_cdc01"]
                            expected = launch == "clk_a" and "qa" in actual
                            self.assertEqual(pairs, [("top.qa", "top.u.y")] if expected else [])

    def test_second_stage_across_a_wire(self):
        leaf = "module receive(input c,x,output logic y); always_ff @(posedge c) y<=x; endmodule\n"
        for width, expr, use, synced in (("", "first", "w", True), ("", "~first", "w", True),
                                         ("[1:0]", "{first,1'b0}", "w[0]", False),
                                         ("[1:0]", "{first,1'b0}", "w[1]", True)):
            for nested in (False, True):
                capture = (f"receive u(clk_b,{use},q);" if nested else
                           f"always_ff @(posedge clk_b) q<={use};")
                body = f"""
logic qa, first;
always_ff @(posedge clk_a) qa<=d;
wire {width} w;
assign w={expr};
{capture}
always_ff @(posedge clk_b) first<=qa;
"""
                for extended in (False, True):
                    with self.subTest(expr=expr, use=use, nested=nested, extended=extended):
                        rows = self.run_cdc(body, extra=leaf, extended=extended)
                        hit, = (c for c in rows if c["source"] == "top.qa" and c["dest"] == "top.first")
                        self.assertEqual((hit["category"], hit["sync_type"]),
                                         ("INFO", "two_ff") if synced else ("VIOLATION", "none"))

    def test_isolated_scalar_inverter(self):
        launch = """
logic qa, first;
always_ff @(posedge clk_a) qa<=d;
always_ff @(posedge clk_b) first<=qa;
"""
        leaf = """
module receive(input c,x,output logic y); always_ff @(posedge c) y<=x; endmodule
module invert(input x, output y); assign y = ~x; endmodule
"""
        clocks = """current_design top
clock -name top.clk_a -domain A -period 8 -edge {0 4}
clock -name top.clk_b -domain B -period 10 -edge {0 5}
"""
        for capture in ("always_ff @(posedge clk_b) q<=~first;",
                        "always_ff @(posedge clk_b) q<=!first;",
                        "wire w=first; always_ff @(posedge clk_b) q<=~w;",
                        "receive u(clk_b,~first,q);",
                        "wire w; invert i(first,w); receive u(clk_b,w,q);"):
            for extended in (False, True):
                with self.subTest(capture=capture, extended=extended):
                    rows = self.run_cdc(launch + capture, extra=leaf, extended=extended, sgdc=clocks)
                    hit, = (r for r in rows if r["source"] == "top.qa" and r["dest"] == "top.first")
                    self.assertEqual((hit["category"], hit["sync_type"], hit.get("sync_stages")),
                                     ("INFO", "two_ff", 2))
                    self.assertIn("polarity", hit["rationale"])
                    self.assertIn("delay", hit["rationale"])
                    self.assertNotIn("sva_assertion_id", hit)
        rows = self.run_cdc(launch + "always_ff @(posedge clk_b) q<=~first;", "--sync-stages", "3")
        hit, = (r for r in rows if r["dest"] == "top.first")
        self.assertEqual((hit["category"], hit.get("sync_stages")), ("VIOLATION", 2))

    def test_inversion_preserves_independent_join_review(self):
        body = self.pair("assign q=a2^b2;").replace("a2 <= a1", "a2 <= ~a1")
        for extended in (False, True):
            rows = self.run_cdc(body, extended=extended)
            self.assertEqual([(r["rule"], r["category"]) for r in rows], [("Ac_cdc03", "CAUTION")] * 2)
            self.assertIn("polarity", rows[0]["rationale"])

    def test_inverter_requires_one_isolated_bit(self):
        body = """
logic qa, first;
always_ff @(posedge clk_a) qa<=d;
always_ff @(posedge clk_b) first<=qa;
wire w=~first;
always_ff @(posedge clk_b) q<=w;
"""
        for old, new in (("~first", "~(first & sel)"), ("~first", "~(~first)"),
                         ("~first", "first ^ 1'b1"), ("~first", "sel ? ~first : first"),
                         ("first<=qa", "if(sel) first<=qa"), ("first<=qa", "first<=~qa"),
                         ("q<=w", "if(sel) q<=w"), ("q<=w", "q<=~w"),
                         ("wire w=~first", "wire #1 w; assign w=~first"),
                         ("wire w=~first", "tri1 w=~first"),
                         ("wire w=~first", "wire [0:0] w=~first"),
                         ("q<=w", "q<=w; wire z=w; peek u(z)"),
                         ("q<=w", "q<=w; always @(posedge clk_b) q<=d"),
                         ("q<=w", "q<=w; always @(posedge clk_b) first<=d"),
                         ("q<=w", "q<=w; always_ff @(posedge clk_b or negedge q) if(!q) r<=0; else r<=d"),
                         ("posedge clk_b) q", "posedge clk_b iff sel) q"),
                         ("posedge clk_b) q", "posedge clk_b or negedge rst_n) if(!rst_n) q<=0; else q"),
                         ("q<=w", "q<=w; assign w=1'b0"), ("q<=w", "q<=w; assign r=w"),
                         ("q<=w", "q<=w; assign r=first"), ("q<=w", "q<=w; always_ff @(posedge clk_b) r<=w"),
                         ("q<=w", "q<=w; always_ff @(posedge first) r<=d"),
                         ("wire w=~first", "wire [1:0] v={first,d}; wire w=~v[sel]"),
                         ("wire w=~first", "wire [1:0] v={first,d}; wire w=~v[1]"),
                         ("logic qa, first", "logic [1:0] qa, first")):
            for extended in (False, True):
                with self.subTest(change=new, extended=extended):
                    rows = self.run_cdc(body.replace(old, new), extended=extended,
                                        extra="module peek(inout wire x); endmodule\n")
                    hit, = (r for r in rows if r["source"] == "top.qa" and r["dest"] == "top.first")
                    self.assertEqual((hit["category"], hit["sync_type"]), ("VIOLATION", "none"))

    def test_hierarchical_alias_taps(self):
        body = """
logic qa, first;
always_ff @(posedge clk_a) qa<=d;
always_ff @(posedge clk_b) first<=qa;
wire w=~first;
always_ff @(posedge clk_b) q<=w;
"""
        for tapped in (True, False):
            alias = "w" if tapped else "other"
            extra = f"""
module inspect(input c,d, output logic y);
  wire w=d;
  always_ff @(posedge c) if (top.{alias}) y<=d;
endmodule
"""
            for consumer in (f"assign r=top.{alias};", f"always_ff @(posedge clk_b) r<=top.{alias};",
                             "inspect u(clk_b,d,r);"):
                for extended in (False, True):
                    with self.subTest(tapped=tapped, consumer=consumer, extended=extended):
                        rows = self.run_cdc(body + "wire other=e; " + consumer, extra=extra, extended=extended)
                        hit, = (r for r in rows if r["dest"] == "top.first")
                        self.assertEqual((hit["category"], hit["sync_type"]),
                                         ("VIOLATION", "none") if tapped else ("INFO", "two_ff"))

    def test_hierarchical_alias_uses_target_instance_and_lane(self):
        extra = """
module expose(input [1:0] x);
  if (1) begin: g
    wire [1:0] bus=x;
  end
endmodule
module inspect(input c, output logic y);
  always_ff @(posedge c) y<=top.live.g.bus[LANE];
endmodule
"""
        body = """
logic qa, first;
always_ff @(posedge clk_a) qa<=d;
always_ff @(posedge clk_b) first<=qa;
always_ff @(posedge clk_b) q<=~first;
expose live({e,first}), other({first,d});
inspect u(clk_b,r);
"""
        for lane in ("0", "1"):
            for extended in (False, True):
                with self.subTest(lane=lane, extended=extended):
                    rows = self.run_cdc(body, extra=extra.replace("LANE", lane), extended=extended)
                    hit, = (r for r in rows if r["dest"] == "top.first")
                    # Lane zero also feeds a plain copy, exposing the first stage to two flops.
                    self.assertEqual((hit["category"], hit["rule"]),
                                     ("VIOLATION", "Ac_cdc05") if lane == "0" else ("INFO", "Ac_cdc01"))

    def test_hierarchical_writes_block_only_the_driven_inverter(self):
        extra = """
module invert(input x, output y);
  wire w=~x;
  assign y=w;
endmodule
module drive; assign top.TARGET.w=1'b0; endmodule
"""
        body = """
logic qa, first;
always_ff @(posedge clk_a) qa<=d;
always_ff @(posedge clk_b) first<=qa;
wire w, other;
invert live(first,w), spare(e,other);
always_ff @(posedge clk_b) q<=w;
"""
        for target in ("live", "spare"):
            for writer in ("assign top.TARGET.w=1'b0;", "drive u();"):
                for extended in (False, True):
                    with self.subTest(target=target, writer=writer, extended=extended):
                        rows = self.run_cdc(body + writer.replace("TARGET", target),
                                            extra=extra.replace("TARGET", target), extended=extended)
                        hit, = (r for r in rows if r["dest"] == "top.first")
                        self.assertEqual((hit["category"], hit["sync_type"]),
                                         ("VIOLATION", "none") if target == "live" else ("INFO", "two_ff"))

    def test_bus_alias_stage_count(self):
        # A register that only copies the bus is another stage, even after
        # a continuous assignment. Computing parity consumes the bus.
        for middle, stages in (("", 2), ("second<=first;", 3)):
            for consumer, copies in (("w", True), ("^w", False)):
                source = "second" if middle else "first"
                width = "[3:0]" if copies else ""
                body = f"""
logic [3:0] launch, first, second;
wire [3:0] w;
logic {width} last;
always_ff @(posedge clk_a) launch<={{d,e,d,e}};
always_ff @(posedge clk_b) begin first<=launch; {middle} end
assign w={source};
always_ff @(posedge clk_b) last<={consumer};
assign q=^last;
"""
                with self.subTest(middle=middle, consumer=consumer):
                    rows = self.run_cdc(body, "--sync-stages", str(stages))
                    row, = (c for c in rows if c["dest"] == "top.first")
                    self.assertEqual(row["category"], "CAUTION" if copies else "VIOLATION")
                    if copies:
                        self.assertEqual(row["sync_stages"], stages)

    def test_each_bit_reaches_only_its_consumers(self):
        # Each decimal digit names the launch flop for a sink bit, LSB first.
        for value, sources in (
                ("i", "0123"), ("~i", "0123"), ("~i[2:1]", "12"),
                ("i ^ 4'b0101", "0123"), ("{2{i[1:0]}}", "0101"),
                ("i << 1", ".012"), ("i >> 1", "123."), ("i << 4", "...."),
                ("$signed(i)", "012333"), ("$unsigned(i)", "0123.."),
                ("$signed(i) >>> 2", "2333"), ("$signed(i) >>> 6", "3333"),
                ("~i", "0123.."), ("{~i[0], i[2], i[3], i[1]}", "1320")):
            self.assert_bridge_sources(f"assign o={value};", sources)

    def assert_bridge_sources(self, wiring, lanes, actual="x", width=4):
        # Each digit names a launch FF. Check every source/receiver pair,
        # including unrelated lanes, through a real module boundary.
        bridge = f"""
module bridge(input wire [{width-1}:0] i, input wire en, output wire [{len(lanes)-1}:0] o);
  {wiring}
endmodule
module capture(input c,x,output logic y); always_ff @(posedge c) y<=x; endmodule
"""
        body = f"""
logic a0,a1,a2,a3,a4;
always_ff @(posedge clk_a) begin a0<=d; a1<=e; a2<=!d; a3<=!e; a4<=sel; end
wire [3:0] x={{a3,a2,a1,a0}};
wire [{len(lanes)-1}:0] m;
bridge p({actual},a4,m);
""" + "".join(f"capture r{k}(clk_b,m[{k}],);\n" for k in range(len(lanes)))
        expected = [(f"top.a{s}", f"top.r{k}.y", "VIOLATION")
                    for k, sources in enumerate(lanes) for s in sources if s != "."]
        for extended in (False, True):
            with self.subTest(wiring=wiring, actual=actual, extended=extended):
                rows = self.run_cdc(body, extra=bridge, extended=extended)
                self.assertCountEqual([(c["source"], c["dest"], c["category"]) for c in rows], expected)

    def test_mux_port_keeps_control_and_only_matching_data_lanes(self):
        self.assert_bridge_sources("assign o=i;", ["024", "134"], "a4?x[3:2]:x[1:0]", 2)
        self.assert_bridge_sources("assign o=en?i[2:1]:i[1:0];", ["014", "124"])
        self.assert_bridge_sources("wire [1:0] hi=i[3:2],lo=i[1:0]; assign o=en?hi:lo;", ["024", "134"])
        self.assert_bridge_sources("assign o=en?i[1:0]:i[2+:2];", ["024", "134"])

    def test_tristate_drivers_keep_all_enables_and_only_live_data(self):
        for off in ("'z", "4'hz"):
            self.assert_bridge_sources(f"assign o=en?i:{off}; assign o=en?{off}:{{i[0],i[3:1]}};",
                                       ["014", "124", "234", "034"])
        # Overlapping enables can contend. Neither driver may hide the other.
        self.assert_bridge_sources("assign o=en?i[1:0]:'z; assign o=i[3]?{i[0],i[2]}:'z;",
                                   ["0234", "0134"])

    def test_carry_and_borrow_reach_higher_lanes_only(self):
        for op in ("+", "-"):
            self.assert_bridge_sources("assign o={i[3],i[2:1]" + op + "{1'b0,i[0]},i[0]};",
                                       ["0", "01", "012", "3"])
            self.assert_bridge_sources(f"assign o=i[1:0]{op}i[3:2];", ["02", "0123"])
            self.assert_bridge_sources(f"assign o=i[2:1]{op}i[0];", ["01", "012"])
            self.assert_bridge_sources(f"assign o=$signed(i[3:1]){op}$signed(i[0]);",
                                       ["01", "012", "0123", "0123"])
        # High bits of a divisor can affect even the lowest bit of a quotient.
        self.assert_bridge_sources("assign o=i[1:0]/i[3:2];", ["0123", "0123"])

    def test_unsigned_sum_stops_after_the_last_possible_carry(self):
        self.assert_bridge_sources("assign o=i[1:0]+i[3:2];", ["02", "0123", "0123", ""])
        self.assert_bridge_sources("assign o=i[0]+i[2:1];", ["01", "012", "012", ""])
        self.assert_bridge_sources("assign o=$signed(i[1:0])+$unsigned(i[3:2]);", ["02", "0123", "0123", ""])
        # Borrow, signed arithmetic and explicit sign extension can change the top bit.
        for value in ("i[1:0]-i[3:2]", "$signed(i[1:0])+$signed(i[3:2])",
                      "4'($signed(i[1:0]))+i[3:2]"):
            self.assert_bridge_sources(f"assign o={value};", ["02", "0123", "0123", "0123"])

    def test_unknown_shift_and_reduction_keep_all_possible_drivers(self):
        for value in ("i >> sel", "i << 1'bx", "^i", "i + 1"):
            with self.subTest(value=value):
                body = f"""
logic a0,a1;
always_ff @(posedge clk_a) begin a0<=d; a1<=e; end
wire [1:0] i={{a1,a0}};
wire [1:0] w={value};
always_ff @(posedge clk_b) q<=w[{"0" if value == "^i" or ">>" in value else "1"}];
"""
                rows = self.run_cdc(body)
                self.assertEqual({c["source"] for c in rows}, {"top.a0", "top.a1"})

    def test_packed_function_reads_only_the_returned_fields(self):
        # Reading all bits for an unused parity sink must not connect them
        # to a function's return value. Unknown code keeps the full fanin.
        for code, result, use, sources in (
                ("", "v.ready", "", {"a"}),
                ("o.hi=v.data; o.lo=v.error;", "o", "", {"b", "c"}),
                ("o.hi=v.data; o.lo=v.error;", "o", ".lo", {"b"}),
                ("o.hi=v.error; o.lo=v.data;", "o", ".lo", {"c"}),
                ("o.hi=v.data; o.lo=v.ready;", "o", ".lo", {"a"}),
                ("o.hi=v.data; o.lo=v.error; if(v.ready) o.lo=v.data;", "o", "", {"a", "b", "c"}),
                ("v.data=v.data^v.ready; o.hi=v.data; o.lo=v.error;", "o", "", {"a", "b", "c"}),
                ("o.hi=v.data; o.lo=v.error; o.lo=unused;", "o", "", {"a", "b", "c"})):
            type_name = "logic" if not code else "payload_t"
            body = f"""
typedef struct packed {{logic ready, error, data;}} bus_t;
typedef struct packed {{logic hi, lo;}} payload_t;
function automatic {type_name} extract(input bus_t v);
  payload_t o;
  logic unused;
  unused=^v;
  {code}
  return {result};
endfunction
logic a,b,c;
always_ff @(posedge clk_a) begin a<=d; b<=e; c<=d; end
bus_t bus;
assign bus='{{ready:a, error:b, data:c}};
{type_name} payload;
assign payload=extract(bus);
always_ff @(posedge clk_b) q<=^payload{use};
"""
            for extended in (False, True):
                with self.subTest(code=code, use=use, extended=extended):
                    rows = self.run_cdc(body, extended=extended)
                    self.assertEqual({c["source"] for c in rows if c["dest"] == "top.q"},
                                     {"top." + s for s in sources})

    def test_sgdc_chain_and_enable(self):
        chain = """
logic s,m;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_b) m<=s;
always_ff @(posedge clk_c) q<=m;
"""
        gate = """
logic s=0,m=0,n=0,t,back=0,a1=0,a2=0;
always_ff @(posedge clk_a) begin
    a1<=back; a2<=a1;
    if(a2) s<=0; else if(e && !s) begin s<=1; t<=d; end
end
always_ff @(posedge clk_b) begin m<=s; n<=m; end
always_ff @(posedge clk_c) begin back<=n; if(n) q<=t; end
"""
        for text, edge in ((self.shared, "posedge"), (self.separate, "posedge"),
                           (self.shared.replace("10 -tag C", "15 -tag C"), "posedge"),
                           (self.shared, "negedge")):
            compatible = text == self.shared and edge == "posedge"
            for extended in (False, True):
                for body, dest, expected in ((chain, "top.m", "two_ff"), (gate, "top.q", "mux_sync")):
                    with self.subTest(sgdc=text, edge=edge, extended=extended, dest=dest):
                        rtl = body.replace("posedge clk_c", f"{edge} clk_c")
                        rows = self.run_cdc(rtl, sgdc=text, extended=extended)
                        row, = (c for c in rows if c["dest"] == dest and c["source_domain"] == "A")
                        self.assertEqual((row["category"], row["sync_type"]),
                                         ("INFO", expected) if compatible else ("VIOLATION", "none"))

    def test_sgdc_joins_and_duplicate_chains(self):
        body = """
logic s,t,m,n,x,y;
always_ff @(posedge clk_a) begin s<=d; t<=e; end
always_ff @(posedge clk_b) begin m<=s; n<=m; end
always_ff @(posedge clk_c) begin x<=t; y<=x; end
"""
        for sink in ("always_ff @(posedge clk_c) q<=y^n;", "assign q=y^n;"):
            for extended in (False, True):
                with self.subTest(sink=sink, extended=extended):
                    rows = self.run_cdc(body + sink, sgdc=self.shared, extended=extended)
                    self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
                    for row in rows:
                        if extended:
                            self.assertIn("join=top.q", row["rationale"])
                    rows = self.run_cdc(body + sink, sgdc=self.separate, extended=extended)
                    self.assertFalse(any(c["rule"] == "Ac_cdc03" for c in rows))

        rows = self.run_cdc(body.replace("x<=t", "x<=s") + "assign {q,r}={n,y};", sgdc=self.shared)
        self.assertEqual(len(rows), 2)
        for row in rows:
            self.assertIn("duplicate=top.s[0]", row["rationale"])
            self.assertNotIn("Ac_cdc11", row["recommendation"])

    def test_async_launch_domain_join_is_not_reconvergence(self):
        # Arrivals launched from asynchronous domains (clk_a, clk_b) join
        # in clk_c: no common-launch coherence exists to lose.
        body = """
logic s,t,a1,a2,b1,b2;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_b) t<=e;
always_ff @(posedge clk_c) begin
  a1<=s; a2<=a1; b1<=t; b2<=b1; q<=a2&b2;
end
"""
        for extended in (False, True):
            rows = self.run_cdc(body, extended=extended)
            self.assertEqual([(c["category"], c["rule"]) for c in rows],
                             [("INFO", "Ac_cdc01"), ("INFO", "Ac_cdc01")])
        # A third arrival sharing clk_a with the first still reconverges
        # with it, even though both joins against the clk_b arrival are
        # exempt: the exempt witness must not mask the same-launch pair.
        mixed = """
logic s,t,u,a1,a2,b1,b2,c1,c2;
always_ff @(posedge clk_b) u<=sel;
always_ff @(posedge clk_a) begin s<=d; t<=e; end
always_ff @(posedge clk_c) begin
  a1<=s; a2<=a1; b1<=t; b2<=b1; c1<=u; c2<=c1; q<=a2&b2&c2;
end
"""
        rows = self.run_cdc(mixed, extended=False)
        by_source = {c["source"]: c for c in rows}
        self.assertEqual(by_source["top.s"]["rule"], "Ac_cdc03")
        self.assertEqual(by_source["top.t"]["rule"], "Ac_cdc03")
        self.assertEqual((by_source["top.u"]["category"], by_source["top.u"]["rule"]),
                         ("INFO", "Ac_cdc01"))

    def test_mux_enable_requires_a_settled_qualifier(self):
        for depth, qualifier, settled in ((2, "w1", False), (2, "mixed", False),
                                          (2, "w2", True), (2, "tick", True),
                                          (3, "w2", False), (3, "w3", True)):
            case = self.held(f"v{depth}") + f"""
logic w1, w2, w3, tick, mixed;
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1; v3<=v2;
    w1<=sel; w2<=w1; w3<=w2;
    tick<=~tick;
    mixed<=sel^tick;
    if(v{depth} && {qualifier}) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(depth=depth, qualifier=qualifier, extended=extended):
                    rows = self.run_cdc(case, "--sync-stages", str(depth), extended=extended)
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if settled else ("VIOLATION", "none"))

    def test_all_that_decides_a_load_must_be_settled(self):
        """The `iff` of the clock, a jump and the limit of a loop gate a load as the condition around it does."""
        for event, load, settled in (
            ("", "if (v2) q <= src;", True),
            ("iff v2", "q <= src;", True),
            ("iff w2", "if (v2) q <= src;", True),
            ("iff sel", "if (v2) q <= src;", False),
            ("iff w1", "if (v2) q <= src;", False),
            ("iff v2", "if (sel) q <= src;", False),
            ("iff v2 or negedge rst_n", "if (!rst_n) q <= 0; else q <= src;", True),
            ("iff sel or negedge rst_n", "if (!rst_n) q <= 0; else if (v2) q <= src;", False),
            ("", "if (v2) for (int i = 0; i < 2; i++) if (i == 1) q <= src;", True),
            ("", "if (v2) for (int i = 0; i < 2; i++) begin if (i == 1 && w2) break; q <= src; end", True),
            ("", "if (v2) for (int i = 0; i < 2; i++) begin if (sel) break; q <= src; end", False),
            ("", "if (v2) for (int i = 0; i < 2; i++) begin if (w2) continue; q <= src; end", True),
            ("", "if (v2) for (int i = 0; i < 2; i++) begin if (sel) continue; q <= src; end", False),
            ("", "for (int i = 0; i < 2; i++) begin if (sel) break; if (v2) q <= src; end", False),
            ("", "if (v2) for (int i = 0; i < (w2 ? 1 : 2); i++) q <= src;", True),
            ("", "if (v2) for (int i = 0; i < (sel ? 1 : 0); i++) q <= src;", False),
            ("", "if (v2) begin : part if (w2) disable part; q <= src; end", True),
            ("", "if (v2) begin : part if (sel) disable part; q <= src; end", False),
            ("", ("if (v2) begin : one if (w2) disable one; load(); end "
                  "if (v2) begin : two if (sel) disable two; load(); end"), False),
            ("iff sel", "if (v2) load();", False),
            ("iff v2 or negedge arst_l", "if (!arst_l) q <= 0; else q <= src;", True),
            ("iff sel or negedge arst_l", "if (!arst_l) q <= 0; else if (v2) q <= src;", False),
            ("or negedge rst_n iff sel", "if (!rst_n) q <= 0; else if (v2) q <= src;", True),
        ):
            case = self.held("v2") + f"""
logic w1, w2;
always_ff @(posedge clk_b) begin v1<=valid; v2<=v1; w1<=sel; w2<=w1; end
task load(); q <= src; endtask
wire arst_l = rst_n;
always_ff @(posedge clk_b {event}) begin {load} end
"""
            for extended in (False, True):
                with self.subTest(event=event, load=load, extended=extended):
                    row, = (c for c in self.run_cdc(case, extended=extended)
                            if (c["source"], c["dest"]) == ("top.src", "top.q"))
                    self.assertEqual(row["sync_type"], "mux_sync" if settled else "none")
                    # The hold search does not follow every loop, which leaves a CAUTION.
                    self.assertIn(row["category"], ("INFO", "CAUTION") if settled else ("VIOLATION",))

    def test_a_write_in_a_case_item_beside_another_element(self):
        for body, dest in (("case (loc) w2: ; (a[0] = w2): x = 1; default: x = 0; endcase a[1] <= raw;", "a"),
                           ("case (loc) (x = raw): ; default: ; endcase", "x")):
            case = f"""logic raw, w1, w2, x, loc = 0; logic [1:0] a;
always_ff @(posedge clk_a) raw <= d;
always_ff @(posedge clk_b) begin loc <= ~loc; w1 <= ~w1; w2 <= w1; end
always @(posedge clk_b) begin {body} end"""
            with self.subTest(body=body):
                self.assertIn(("top.raw", "top." + dest, "VIOLATION"),
                              [(c["source"], c["dest"], c["category"]) for c in self.run_cdc(case)])

    def test_a_synchronous_reset_does_not_decide_a_load(self):
        """It only clears, as an asynchronous one does. One that an unsettled flop drives still counts."""
        load = "if (rst_i) q <= 0; else if (v2) q <= src;"
        for reset, body, settled in (
            ("1'b0", "if (!rst_n) q <= 0; else if (v2) q <= src;", True),
            ("1'b0", "if (rst_n == 1'b0) q <= 0; else if (v2) q <= src;", True),
            ("1'b0", "if (rst_n) begin if (v2) q <= src; end else q <= 0;", True),
            ("1'b0", "if (!rst_n || w2) q <= 0; else if (v2) q <= src;", True),
            ("1'b0", "if (!rst_n || w1) q <= 0; else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) q <= 0; else if (d) q <= src;", False),
            ("1'b0", "if (!rst_n) q <= src; else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) q <= q; else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) w3 <= 0; else if (v2) q <= src;", False),
            ("1'b0", "if (v2 && rst_n) q <= src;", False),
            ("1'b0", "if (v2) begin if (!rst_n) q <= 0; else q <= src; end", True),
            # A load that needs the reset signal is not only held back by it.
            ("1'b0", "if (!rst_n) q <= 0; if (!rst_n && v2) q <= src;", False),
            ("1'b0", "if (!rst_n) q <= 0; else if (v2 && rst_n) q <= src;", False),
            # What the reset clears must be what the load writes.
            ("1'b0", "if (!rst_n) st.b <= 0; else if (v2) st.a <= src;", False),
            ("1'b0", "if (!rst_n) st.a <= 0; else if (v2) st.a <= src;", True),
            ("1'b0", "if (!rst_n) st <= '0; else if (v2) st.a <= src;", True),
            ("1'b0", "if (!rst_n) two[0] <= 0; else if (v2) two[1] <= src;", False),
            ("1'b0", "if (!rst_n) two <= 0; else if (v2) two[1] <= src;", True),
            ("1'b0", "if (!rst_n) two[w2] <= 0; else if (v2) two[1] <= src;", False),
            ("!rs[1]", load, True),
            ("!rs[0]", load, False),
            ("early.a", load, False),
            ("early_rows[0]", load, False),
            # A clear that does not always happen leaves the reset as a part of the enable.
            ("1'b0", "if (!rst_n) begin if (!v2) q <= 0; end else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) case (v2) 0: q <= 0; endcase else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) for (int i = 0; i < w2; i++) q <= 0; else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) begin : b if (v2) disable b; q <= 0; end else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) un.a[0] <= 0; else if (v2) un.a[1] <= src;", False),
            ("1'b0", "if (!rst_n) for (int i = 0; i < 0; i++) q <= 0; else if (v2) q <= src;", False),
            ("1'b0", "if (!rst_n) q <= {<<{src}}; else if (v2) q <= src;", False),
            # The name does not tell which level resets.
            ("1'b0", "if (rst_n) q <= 0; else if (v2) q <= src;", True),
            ("1'b0", "if (v2) begin if (!rst_n) q <= src; else q <= 0; end", True),
            ("1'b0", "if (d) q <= 0; else if (v2) q <= src;", False),
            ("!rst_n", load, True),
            ("!rst_n | w2", load, True),
            ("!rst_n | w1", load, False),
            ("raw", load, False),
            ("raw", load.replace("<= src", "<= src ^ raw"), False),
        ):
            case = self.held("v2") + f"""
logic w1, w2, w3, raw; logic [1:0] rs, two; struct packed {{logic a, b;}} st, early;
logic [1:0][0:0] early_rows; union {{logic [1:0] a, b;}} un;
always_ff @(posedge clk_b) begin early.a <= raw; early.b <= v2; early_rows <= {{early_rows[0], raw}}; end
always_ff @(posedge clk_a) raw <= sel;
always_ff @(posedge clk_b) begin rs<={{rs[0],rst_n}}; v1<=valid; v2<=v1; w1<=sel; w2<=w1; end
wire rst_i = {reset};
always_ff @(posedge clk_b) begin {body} end
"""
            for extended in (False, True):
                with self.subTest(reset=reset, body=body, extended=extended):
                    row, = (c for c in self.run_cdc(case, extended=extended) if c["source"] == "top.src")
                    self.assertEqual(row["sync_type"], "mux_sync" if settled else "none")
                    self.assertIn(row["category"], ("INFO", "CAUTION") if settled else ("VIOLATION",))

    def test_a_gated_clock_event_is_an_enable_of_the_stage(self):
        """A flop under `iff` holds its value as one under `if` does, so it is no further stage."""
        for event, held in (("iff e2", ""), ("", "if (e2)")):
            for gate in ("e", "sel"):
                body = f"""
logic s1, s2, s3, src, e1, e2;
always_ff @(posedge clk_a) src <= d;
always_ff @(posedge {'clk_b' if gate == 'e' else 'clk_a'}) begin e1 <= {gate}; e2 <= e1; end
always_ff @(posedge clk_b {event if gate == 'sel' else ''}) {held if gate == 'sel' else ''} begin s1 <= src; s2 <= s1; end
always_ff @(posedge clk_b {event}) {held} s3 <= s2;
assign q = s3;
"""
                for depth, category in ((2, "INFO"), (3, "VIOLATION")):
                    with self.subTest(event=event, gate=gate, depth=depth):
                        row, = (c for c in self.run_cdc(body, "--sync-stages", str(depth))
                                if (c["source"], c["dest"]) == ("top.src", "top.s1"))
                        self.assertEqual((row["category"], row["sync_type"], row["sync_stages"]),
                                         (category, "two_ff", 2))

    def test_a_variable_of_the_block_stands_for_what_it_is_computed_from(self):
        """A counter or temporary in a load condition is no signal, but one of the same name outside is."""
        for load, settled in (
            ("if (v2 && i) for (int i = 0; i < 2; i++) q <= src;", False),
            ("if (v2) if (i) foreach (w[i]) q <= src;", False),
            ("if (v2) for (int i = 0; i < 2; i++) begin if (i[0]) continue; q <= src; end", True),
            ("if (v2) for (int i = 0; i < 2; i++) if (i[0]) q <= src;", True),
            ("if (v2) begin automatic int k = 0; while (k < 2) begin q <= src; k++; end end", True),
            ("if (v2) begin automatic int k = 0; do begin q <= src; k++; end while (k < 2); end", True),
            ("if (v2) begin automatic int k = sel; while (k < 2) begin q <= src; k++; end end", False),
            ("if (v2) begin automatic int k = 0; while (k < 2) begin q <= src; k += sel ? 1 : 2; end end", False),
            ("if (v2) begin automatic int k = 0; while (k < 2) begin q <= src; if (w1) k++; k++; end end", False),
            ("n = 0; if (v2) while (n < 2) begin q <= src; n = n + 1; end", True),
            ("if (v2) for (n = 0; n < 2; n = n + 1) begin if (n == 1) break; q <= src; end", True),
            ("if (v2) begin : part for (int j = 0; j < 2; j++) if (w[j]) disable part; q <= src; end", True),
            ("if (v2) begin : part for (n = 0; n < 2; n = n + 1) if (w[n]) disable part; q <= src; end", True),
            ("if (v2) begin : part for (int j = w1; j < 2; j++) if (w[j]) disable part; q <= src; end", False),
            ("if (v2) begin : part for (int j = 0; j < 2; j++) if (raw[j]) disable part; q <= src; end", False),
            ("for (n = 0; n < (w1 ? 1 : 2); n = n + 1); if (v2 && n == 2) q <= src;", False),
            (("if (v2) begin automatic logic stop = w2; for (int j = 0; j < 2; j++) begin if (stop) break; "
              "q <= src; end end"), True),
            (("if (v2) begin automatic logic stop = w1; for (int j = 0; j < 2; j++) begin if (stop) break; "
              "q <= src; end end"), False),
            # After its loop a counter tells whether a jump has left the loop, and whether the loop ran at all.
            ("for (n = 0; n < 2; n = n + 1) if (raw[n]) break; if (v2 && n == 2) q <= src;", False),
            ("for (n = 0; n < 2; n = n + 1) if (w[n]) break; if (v2 && n == 2) q <= src;", True),
            ("begin : part for (n = 0; n < 2; n++) if (raw[n]) disable part; end if (v2 && n == 2) q <= src;", False),
            ("n = 0; if (w1) for (n = 0; n < 2; n = n + 1); if (v2 && n == 2) q <= src;", False),
            ("n = 0; if (w2) for (n = 0; n < 2; n = n + 1); if (v2 && n == 2) q <= src;", True),
            (("begin automatic logic none; for (n = 0; n < 2; n++) if (raw[n]) break; none = n == 2; "
              "if (v2 && none) q <= src; end"), False),
            (("for (int j = 0; j < 2; j++) begin for (n = 0; n < 2; n++) if (raw[n]) break; "
              "if (v2 && n == 2) q <= src; end"), False),
            # So does what else the header of a loop or a system function writes.
            (("begin automatic int k = 0; for (int j = 0; j < 2; j++, k += raw[j]); "
              "if (v2 && k == 0) q <= src; end"), False),
            (("begin automatic int k = 0; for (int j = 0; j < 2; j++, k += w[j]); "
              "if (v2 && k == 0) q <= src; end"), True),
            (("begin automatic logic s = 0; n = 0; while ((s = w1) && n < 2) n++; "
              "if (v2 && s) q <= src; end"), False),
            (("begin automatic logic ok; automatic onoff_t go = OFF; ok = $cast(go, w1); "
              "if (v2 && go == ON) q <= src; end"), False),
            (("begin automatic onoff_t go = OFF; automatic logic ok = $cast(go, w1); "
              "if (v2 && go == ON) q <= src; end"), False),
            ("if (v2) begin : part foreach (w[j]) if (w[j]) disable part; q <= src; end", True),
            ("begin automatic logic go; go = 0; if (w2) go = 1; if (v2 && go) q <= src; end", True),
            ("begin automatic logic go; go = 0; if (w1) go = 1; if (v2 && go) q <= src; end", False),
            ("begin automatic logic v2 = w2; if (v2) q <= src; end", False),
            ("begin automatic logic go; go = w2; bump(go); if (v2 && go) q <= src; end", False),
            ("begin automatic logic [1:0] go; go = 0; go[w1] = 1; if (v2 && go[0]) q <= src; end", False),
            # The body, also a task that it calls, can move the counter to the end.
            (("begin automatic int k = 0; for (int j = 0; j < 2; j++) begin k++; if (raw[j]) j = 2; end "
              "if (v2 && k == 2) q <= src; end"), False),
            (("begin automatic int k = 0; for (int j = 0; j < 2; j++) begin k++; if (w[j]) j = 2; end "
              "if (v2 && k == 2) q <= src; end"), True),
            ("for (int j = 0; j < 2; j++) begin if (v2) q <= src; if (raw[j]) j++; end", False),
            (("begin automatic int k = 0; for (int j = 0; j < 2; j++) begin k++; skip(j); end "
              "if (v2 && k == 2) q <= src; end"), False),
            (("begin automatic int k = 0; for (int j = 0; j < 2; j++) begin k++; "
              "for (int l = 0; l < 2; l++) if (raw[l]) j = 2; end if (v2 && k == 2) q <= src; end"), False),
            # An operand that is not always evaluated writes only then.
            ("begin automatic logic s = 0; n = 0; if (w1 && (s = 1)) n = 1; if (v2 && s) q <= src; end", False),
            ("begin automatic logic s = 0; n = 0; if (w2 && (s = 1)) n = 1; if (v2 && s) q <= src; end", True),
            ("begin automatic logic s = 0; n = 0; if (w1 || (s = 1)) n = 1; if (v2 && s) q <= src; end", False),
            ("begin automatic logic s = 0; n = w1 ? (s = 1) : 0; if (v2 && s) q <= src; end", False),
            ("begin automatic logic s = 0; automatic logic t = w1 && (s = 1); if (v2 && s) q <= src; end", False),
            ("begin automatic logic s = 0; if (w1 &&& (s = 1)) n = 1; if (v2 && s) q <= src; end", False),
            ("begin automatic logic s = 0; case (1'b1) (s = w1): n = 1; endcase if (v2 && s) q <= src; end", False),
            ("begin automatic logic s = 0; case (1'b1) w1: n = 1; (s = 1): n = 0; endcase if (v2 && s) q <= src; end",
             False),
            ("begin automatic logic s = 0; case (1'b1) w2: n = 1; (s = 1): n = 0; endcase if (v2 && s) q <= src; end",
             True),
            (("begin automatic logic s = 0; for (int j = (s = w1) ? 0 : 1; j < 2; j++) n = 1; "
              "if (v2 && s) q <= src; end"), False),
            # An output of a function is not read by the call, and hides a flop of its name.
            (("begin automatic logic o, stop = copy(w2, o); for (int j = 0; j < 2; j++) begin if (stop) break; "
              "if (v2) q <= src; end end"), True),
            ("begin automatic logic w2 = 0; automatic logic t = copy(w1, w2); if (v2 && w2) q <= src; end", False),
        ):
            case = self.held("v2") + f"""
typedef enum logic {{OFF, ON}} onoff_t;
logic w1, w2, i; logic [1:0] w, raw; integer n;
always_ff @(posedge clk_b) begin v1<=valid; v2<=v1; w1<=sel; w2<=w1; w<={{2{{w2}}}}; end
always_ff @(posedge clk_a) begin i<=d; raw<={{2{{d}}}}; end
task automatic bump(inout logic x); x = x ^ sel; endtask
task automatic skip(inout int x); if (sel) x = 2; endtask
function automatic logic copy(input logic x, output logic y); y = x; return x; endfunction
always @(posedge clk_b) begin {load} end
"""
            for extended in (False, True):
                with self.subTest(load=load, extended=extended):
                    row, = (c for c in self.run_cdc(case, extended=extended)
                            if (c["source"], c["dest"]) == ("top.src", "top.q"))
                    self.assertEqual(row["sync_type"], "mux_sync" if settled else "none")

    def test_an_iff_that_holds_nothing_is_no_enable(self):
        """`iff rst_n`, a constant and the `iff` of the reset event leave a stage as it is without them."""
        for event in ("", "iff rst_n", "iff rst_n == 1", "iff 1'b1", "iff ON", "iff ON == 1", "reset iff e"):
            clock, reset = ("", event.removeprefix("reset ")) if event.startswith("reset") else (event, "")
            head = f"""
localparam bit ON = 1;
logic s1, s2, s3, src, raw;
always_ff @(posedge clk_a) begin src <= d; raw <= sel; end
assign q = s3;
always_ff @(posedge clk_b {clock} or negedge rst_n {reset}) if (!rst_n) begin s1 <= 0; s2 <= 0; s3 <= 0; end else
"""
            for load, expected in (("s1 <= src;", ("INFO", "three_ff", 3)),
                                   ("if (raw) s1 <= src; else s1 <= 0;", ("VIOLATION", "none", None))):
                with self.subTest(event=event, load=load):
                    rows = self.run_cdc(head + f"begin {load} s2 <= s1; s3 <= s2; end", "--sync-stages", "3")
                    row, = (c for c in rows if (c["source"], c["dest"]) == ("top.src", "top.s1"))
                    self.assertEqual((row["category"], row["sync_type"], row.get("sync_stages")), expected)

    def test_the_iff_of_a_clocking_block_is_a_crossing_of_its_own(self):
        for event, setup in (("posedge clk_b iff raw", ""),
                             ("cb", "clocking cb @(posedge clk_b iff raw); endclocking")):
            with self.subTest(event=event):
                rows = self.run_cdc(f"""
logic raw;
always_ff @(posedge clk_a) raw <= d;
{setup}
always_ff @({event}) q <= sel;
""")
                self.assertIn(("top.raw", "top.q", "VIOLATION"),
                              [(c["source"], c["dest"], c["category"]) for c in rows])

    def test_mux_qualifier_tracks_input_through_comb_and_ports(self):
        cell = """
module combine(input logic [1:0] x, output logic y);
    assign y = x[0] ^ x[1];
endmodule
"""
        for driver, safe in (("wire x = tick ^ sel;", False),
                             ("wire x; combine u({sel,tick},x);", False),
                             ("wire x; combine u({other,tick},x);", True),
                             ("wire [1:0] bus = {sel, tick}; wire x = bus[0];", True),
                             ("wire [1:0] bus = {sel, tick}; wire x = bus[1];", False),
                             ("wire x = sel ? tick : other;", False),
                             ("wire c = 1'b0; wire x = tick | c;", True), ("wire x = 1'b1;", True),
                             ("wire c; wire x = tick | c;", False)):
            case = self.held("v2") + f"""
logic tick, other, mixed;
{driver}
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1;
    tick<=~tick; other<=~other;
    mixed<=x;
    if(v2 && mixed) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(driver=driver, extended=extended):
                    rows = self.run_cdc(case, extended=extended, extra=cell)
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if safe else ("VIOLATION", "none"))

    def test_mux_qualifier_that_feeds_itself(self):
        """A toggle is settled whatever holds its next value, unless something else gets into it."""
        for step, settled in (("tick <= ~tick;", True), ("t = ~tick; tick <= t;", True), ("tick <= w;", True),
                              ("t = tick ? 1'b0 : 1'b1; tick <= t;", True), ("t = tick ^ sel; tick <= t;", False),
                              ("t = tick ^ y; tick <= t;", False), ("tick <= tick ^ y;", False)):
            for extended in (False, True):
                with self.subTest(step=step, extended=extended):
                    rows = self.run_cdc(self.held("v2") + f"""
logic tick, t, y;
wire w = ~tick;
macro u(y);
always @(posedge clk_b) begin v1<=valid; v2<=v1; {step} if(v2 && tick) q<=src; end
""", extended=extended, extra="module macro(output logic y); endmodule\n")
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if settled else ("VIOLATION", "none"))

    def test_mux_enable_respects_counted_stages(self):
        for tail, enough in (("v3<=v2;", True), ("if(sel) v3<=v2;", False),
                             ("v3<=v2; r<=v2;", False)):
            case = self.held("v3") + f"""
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1;
    {tail}
    if(v3) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(tail=tail, extended=extended):
                    rows = self.run_cdc(case, "--sync-stages", "3", extended=extended)
                    valid, = (c for c in rows if c["dest"] == "top.v1" and c["rule"] != "Ac_cdc12")
                    self.assertEqual(valid["sync_stages"], 3 if enough else 2)
                    row, = (c for c in rows if c["dest"] == "top.q")
                    self.assertEqual((row["category"], row["sync_type"]),
                                     ("INFO", "mux_sync") if enough else ("VIOLATION", "none"))

    def test_first_stage_cannot_enable_its_own_copy(self):
        for control in ("v1", "sel"):
            case = f"""
logic src, valid, v1, v2;
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
always_ff @(posedge clk_b) begin
    v1<=valid;
    if({control}) v2<=v1;
    if(v2) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(control=control, extended=extended):
                    rows = self.run_cdc(case, extended=extended)
                    kinds = {c["source"]: c["sync_type"] for c in rows}
                    self.assertEqual(kinds, {"top.src": "none", "top.valid": "none"} if control == "v1" else
                                     {"top.src": "mux_sync", "top.valid": "two_ff"})

    def test_enable_from_a_stage_of_a_shift_register(self):
        """A stage is the same enable whether it is a register or a bit of one."""
        def capture(shift, condition, *args):
            """The payload row, where S0, S1, S2 stand for the stages and `shift` is (declaration, statement, names)."""
            declared, statement, names = shift

            def named(text):
                return re.sub(r"\bS([0-2])\b", lambda stage: names[int(stage[1])], text)
            taps = " ".join(f"{tap}<={value};" for tap, value in (("t", "S2"), ("u", "S1"), ("v", "{v[0],S1}"))
                            if re.search(rf"\b{tap}\b", condition))
            body = declared + self.held(named("S2")) + named(f"""
logic tick, far, t, u;
logic [1:0] v, bus, b0, b1;
logic [2:0] pin;
logic pin1, pin2;
always_ff @(posedge clk_a) begin far<=sel; bus<={{d,sel}}; end
always_ff @(posedge clk_b) begin
    {statement}
    tick<=~tick; b0<=bus; b1<=b0; pin<={{pin[1:0],sel}}; pin1<=pin[0]; pin2<=pin1; {taps}
    if({condition}) q<=src;
end
""")
            row, = (c for c in self.run_cdc(body, *args) if (c["source"], c["dest"]) == ("top.src", "top.q"))
            if row["sync_type"] == "mux_sync" and condition == "S1":
                self.assertIn(f"synchronized enable top.{names[1]}.", row["recommendation"])
            return row["category"], row["rule"], row["sync_type"], row["hold_check"]["status"]

        def flops(enable=""):
            return "logic s0=0, s1=0, s2=0;", enable + "begin s0<=valid; s1<=s0; s2<=s1; end", ["s0", "s1", "s2"]
        up, down = ["s[0]", "s[1]", "s[2]"], ["s[2]", "s[1]", "s[0]"]
        shifts = {
            "up": ("logic [2:0] s=0;", "s<={s[1:0],valid};", up),
            "down": ("logic [2:0] s=0;", "s<={valid,s[2:1]};", down),
            "ascending": ("logic [0:2] s=0;", "s<={valid,s[0:1]};", up),
            "bits": ("logic [2:0] s=0;", "begin s[0]<=valid; s[1]<=s[0]; s[2]<=s[1]; end", up),
            "loop": ("logic [2:0] s=0;", "for(int i=0;i<3;i++) s[i]<=i==0 ? valid : s[i-1];", up),
            "array": ("logic s [3]='{default:0};", "s<='{valid,s[0],s[1]};", up),
            "next": ("logic [2:0] s=0, n;", "begin n={s[1:0],valid}; s<=n; end", up),
            "part": ("logic [4:0] s=0;", "begin s[1]<=valid; s[2]<=s[1]; s[3]<=s[2]; end", ["s[1]", "s[2]", "s[3]"]),
        }
        for stages, conditions in (("2", {
                "S1": True, "S2": True, "S1 && S2 && tick": True, "S1 != S2": True, "S2 ^ S1": True, "S1 && !S2": True,
                "S2 != t": True, "t ^ S2": True, "S1 ^ u": True,
                "S0": False, "S0 ^ S1": False, "S2 != S0": False, "S1 && S0": False, "S2 ^ u": False, "S1 != t": False,
                "S1 || tick": False, "!S1": False}),
                ("3", {"S2": True, "t": True, "t ^ S2": True, "S2 && pin[2]": True,
                       "S1": False, "S1 != S2": False, "S1 && S2": False, "S2 && pin[1]": False, "S2 && pin1": False})):
            for condition, accepted in conditions.items():
                expected = capture(flops(), condition, "--sync-stages", stages)
                self.assertEqual(expected[2] == "mux_sync", accepted, condition)
                for form, shift in shifts.items():
                    if form == "part" and stages == "3":
                        continue  # a flop that is a part of a vector is no third stage
                    with self.subTest(form=form, condition=condition, stages=stages):
                        self.assertEqual(capture(shift, condition, "--sync-stages", stages), expected)
        # An enable from the other clock, or from the first stage, can stop any stage at any time.
        for enable, accepted in (("if(tick) ", {"S1", "t"}), ("if(!S2) ", {"S1", "t"}),
                                 ("if(far) ", {"t"}), ("if(valid) ", set()), ("if(!S0) ", set())):
            for condition in ("S1", "t"):
                expected = capture(flops(enable), condition)
                self.assertEqual(expected[2] == "mux_sync", condition in accepted, enable + condition)
                with self.subTest(enable=enable, condition=condition):
                    declared, statement, names = shifts["up"]
                    self.assertEqual(capture((declared, enable + statement, names), condition), expected)
        declared, statement, names = shifts["up"]
        self.assertEqual(capture((declared, "if(far) s<={s[1:0],valid&far};", names), "S1")[2], "none")
        # The same holds if that is the data of the register, too.
        for statement, accepted in (("w<={w[0],far};", True), ("if(tick) w<={w[0],far};", True),
                                    ("if(far) w<={w[0],far};", False), ("if(!far) w<=0; else w<={w[0],far};", False)):
            with self.subTest(statement=statement):
                own = "logic [2:0] s=0; logic [1:0] w;", "s<={s[1:0],valid}; " + statement, names
                self.assertEqual(capture(own, "S1 && w[1]")[2] == "mux_sync", accepted)
        # A toggle handshake compares with the last value that it took.
        for declared, statement, names in (flops(), shifts["up"], shifts["loop"]):
            with self.subTest(statement=statement):
                toggle = declared + "logic seen=0;", statement + " if(S2!=seen) seen<=S2;", names
                self.assertEqual(capture(toggle, "S2 != seen")[2], "mux_sync")
                # The raw request must not decide when another term of the condition loads.
                for load, accepted in (("if(S1) g<=tick;", True), ("if(valid) g<=tick;", False),
                                       ("if(!valid) g<=0; else g<=tick;", False), ("g<=valid ? tick : g;", False)):
                    guarded = declared + "logic g;", f"{statement} {load}", names
                    self.assertEqual(capture(guarded, "S1 && g")[2] == "mux_sync", accepted, load)
        last = "logic [3:0] s=0; wire [1:0] w={d,sel}; logic [2:0][1:0] m; logic x;", "s<={s[2:0],valid};", ["s[0]", "s[1]", "s[3]"]
        words = last[0], last[1] + " if(tick) m<={m[1:0],w}; x<=m[1][0];", last[2]
        for shift, condition, accepted in ((last, "S2", True), (last, "S2 && pin2", False), (words, "S2 && x", False)):
            self.assertEqual(capture(shift, condition, "--sync-stages", "4")[2] == "mux_sync", accepted, condition)
        # `x` is behind three stages of one pin and two of another. The nearer one counts, whichever comes first.
        paths = "a<={a[1:0],sel};", "c0<=d; c1<=c0;"
        for order in (paths, paths[::-1]):
            five = ("logic [4:0] s=0; logic [2:0] a; logic c0, c1; logic [1:0] x, y, z;",
                    "s<={s[3:0],valid}; " + " ".join(order) + " x<={c1,a[2]}; y<=x; z<=y;", ["s[0]", "s[1]", "s[4]"])
            for condition, accepted in (("S2 && z[0]", True), ("S2 && y[0]", False)):
                with self.subTest(order=order, condition=condition):
                    self.assertEqual(capture(five, condition, "--sync-stages", "5")[2] == "mux_sync", accepted)
        # Only a stage and the one right after it show an edge. A bit of any other register is no stage.
        four = "logic [3:0] s=0;", "s<={s[2:0],valid};", up
        words = "logic [3:0] s=0;", "s<={s[1:0],valid,tick};", up
        part = "logic [4:0] s=0;", "s[3:1]<={s[2:1],valid};", ["s[1]", "s[2]", "s[3]"]
        declared, statement, names = flops()
        beside = declared + "logic [1:0] w;", f"{statement} w<={{tick,s1}};", names
        twice = declared + "logic [1:0] w;", f"{statement} w<={{s1,s1}};", names
        for shift, condition, accepted in (
                (beside, "S1 != w", False), (twice, "S1 != w", True),
                (four, "S1 ^ S2", True), (four, "S1 ^ s[3]", False),
                (shifts["up"], "S1 ^ v[0]", True), (shifts["up"], "v[1] ^ v[0]", True),
                (shifts["up"], "S1 ^ v[1]", False), (shifts["up"], "v != v[1]", False),
                (words, "s[2]", False), (words, "s[3]", False), (shifts["up"], "b1[0]", False),
                (part, "S1", False), (part, "t", True)):
            with self.subTest(shift=shift[1], condition=condition):
                self.assertEqual(capture(shift, condition)[2] == "mux_sync", accepted)

    def test_enable_beside_the_request_in_one_register(self):
        """A register can hold other signals next to the request. Only a copy of the request is an enable."""
        cells = """
module chain #(parameter W=1)(input logic clk, input logic [W-1:0] d, output logic [W-1:0] q);
    logic [W-1:0] ff [2];
    always_ff @(posedge clk) begin ff[0]<=d; for(int i=1;i<2;i++) ff[i]<=ff[i-1]; end
    assign q=ff[1];
endmodule
module lanes #(parameter W=1)(input logic clk, input logic [W-1:0] d, output logic [W-1:0] q);
    logic [W-1:0] m;
    always_ff @(posedge clk) for(int i=0;i<W;i++) begin m[i]<=d[i]; q[i]<=m[i]; end
endmodule
"""
        for statement, enables in (
                ("s0<=valid; s1<=s0; w<={tick,s1};", {"w[0]": True, "w[1]": False, "w": False}),
                ("s0<=valid; s1<=s0; w<={tick,s1}; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("w<={tick,valid}; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("w<={tick,valid}; v<={w[0],w[1]};", {"v[0]": False, "v[1]": True, "v": False}),
                ("w[0]<=valid; w[1]<=tick; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("w<={tick,valid}; v<=swap(w);", {"v[0]": False}),
                ("w<={far,valid}; v<=w;", {"v[0]": True, "v[1]": True, "v": False}),
                ("p<={p[3:0],tick,valid};", {"p[4]": True, "p[5]": False}),
                ("p<={tick,valid,p[5:2]};", {"p[0]": True, "p[1]": False}),
                ("if(!t) p<={p[3:0],tick,valid};", {"p[4]": True, "p[5]": False}),
                ("a<='{{tick,valid},a[0],a[1]};", {"a[2][0]": True, "a[2][1]": False}),
                ("m<={m[1:0],{tick,valid}};", {"m[2][0]": True, "m[2][1]": False}),
                ("m[0]<={tick,valid}; for(int i=1;i<3;i++) m[i]<=m[i-1];", {"m[2][0]": True, "m[2][1]": False}),
                ("for(int i=0;i<3;i++) m[i]<=i==0 ? {valid,tick} : m[i-1];", {"m[2][1]": True, "m[2][0]": False}),
                ("if(!t) for(int i=0;i<3;i++) m[i]<=i==0 ? both : m[i-1];", {"m[2][0]": True, "m[2][1]": False}),
                ("n[0]<={n[0][1:0],valid}; n[1]<={n[1][1:0],tick};", {"n[0][2]": True, "n[1][2]": False}),
                # A net or a port joins the signals. A register that reads it has one input by name.
                ("w<=both; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("s0<=valid; s1<=s0; w<=late;", {"w[0]": True, "w[1]": False, "w": False}),
                ("s0<=valid; s1<=s0; for(int i=0;i<2;i++) w[i]<=late[i];", {"w[0]": True, "w[1]": False, "w": False}),
                ("for(int i=0;i<2;i++) w[i]<=both[i]; v<={w[0],w[1]};", {"v[0]": False, "v[1]": True}),
                ("if(t) begin w<=0; v<=0; end else for(int i=0;i<2;i++) begin w[i]<=both[i]; v[i]<=w[i]; end",
                 {"v[0]": True, "v[1]": False}),
                ("w<=both; if(tick) v<='1; else for(int i=0;i<2;i++) v[i]<=w[i];", {"v[0]": True, "v[1]": False}),
                # Every bit is a copy of the request.
                ("s0<=valid; s1<=s0; w<={s1,s1};", {"w[0]": True, "w": True}),
                # A function of the request in the first stage. Ac_cdc02 tells about it.
                ("w<=same; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("for(int i=0;i<2;i++) w[i]<=same[i]; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("w<=some; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                ("for(int i=0;i<2;i++) w[i]<=some[i]; v<=w;", {"v[0]": True, "v[1]": False, "v": False}),
                # The bit model does not know this function. A register that holds nothing else needs no answer.
                ("s0<=one; s1<=s0;", {"s1": True}),
                ("v<={v[0],one};", {"v[1]": True}),
                ("w<={tick,one}; v<=w;", {"v[0]": False, "v[1]": False}),
                # A loop that copies the field of an unpacked struct is not followed.
                ("u<='{x:{tick,valid},y:tick}; for(int i=0;i<2;i++) v[i]<=u.x[i];", {"v[0]": False, "v[1]": False}),
                ("", {"words[0]": True, "words[1]": False, "words": False, "bits[0]": True, "bits[1]": False})):
            for enable, accepted in enables.items():
                condition = "t" if "[" in enable else enable
                rows = self.run_cdc("logic t;" + self.held("t") + f"""
logic s0, s1, tick, far;
logic [1:0] w, v;
logic [5:0] p;
logic [1:0] a [3];
logic [2:0][1:0] m;
logic [1:0][2:0] n;
typedef struct {{logic [1:0] x; logic y;}} pair;
pair u;
logic [1:0] st;
wire [1:0] both={{tick,valid}}, late={{tick,s1}}, same={{tick,valid==tick}}, some={{tick,|st}}, words, bits;
wire one=$onehot(valid);
chain #(2) by_word(clk_b,{{sel,valid}},words);
lanes #(2) by_bit(clk_b,{{sel,valid}},bits);
function automatic logic [1:0] swap(logic [1:0] x); return {{x[0],x[1]}}; endfunction
always_ff @(posedge clk_a) begin far<=sel; st<={{far,valid}}; end
always_ff @(posedge clk_b) begin
    tick<=~tick; {statement} t<={enable};
    if({condition}) q<=src;
end
""", extra=cells)
                row, = (c for c in rows if (c["source"], c["dest"]) == ("top.src", "top.q"))
                with self.subTest(statement=statement, enable=enable):
                    self.assertEqual(row["sync_type"] == "mux_sync", accepted, row)

    def test_condition_reads_a_part_of_a_register(self):
        """The reset of a whole struct makes a flop that is always stable. That says nothing of the fields."""
        for reset in ("st<='0;", "st.pin<=0; st.v[0]<=0;", ""):
            for load, stages, accepted in (
                    ("if(s1 && st.pin) q<=src;", "2", False), ("if(s1 && !st.pin) q<=src;", "2", False),
                    ("if(s1 && st[4]) q<=src;", "2", False), ("if(s1 && st!=0) q<=src;", "2", False),
                    ("if(s1 && st.v[0]) q<=src;", "2", False), ("q<=s1 && st.pin ? src : q;", "2", False),
                    ("if(st.req) q<=src;", "3", False), ("if(s2 && st.req) q<=src;", "3", False),
                    # The condition can be deeper, or in a function.
                    ("q<=s1 ? (st.pin ? src : q) : q;", "2", False), ("q<=s1 ? (pin ? src : q) : q;", "2", False),
                    ("if(s1 && open()) q<=src;", "2", False), ("if(s1 && ready()) q<=src;", "2", False),
                    ("if(s1 && lone.pin) q<=src;", "2", False),
                    ("if(s1 && st.busy) q<=src;", "2", True), ("if(s1 && st[2]) q<=src;", "2", True),
                    ("if(st.req) q<=src;", "2", True), ("if(s2 && st.busy) q<=src;", "3", True),
                    ("q<=s1 ? (st.busy ? src : q) : q;", "2", True), ("if(s1 && idle()) q<=src;", "2", True)):
                if accepted and not reset.startswith("st<="):
                    continue  # no flop has the name of the struct
                second = "s0" if stages == "2" else "tick"  # else st.req alone is behind s0
                rows = self.run_cdc("logic s0, s1, s2, tick, pin;" + self.held("s2") + f"""
typedef struct packed {{logic pin, req, busy; logic [1:0] v;}} state;
state st;
struct packed {{logic pin;}} lone;
always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) lone<='0; else lone.pin<=sel;
function automatic logic open(); return st.pin; endfunction
function automatic logic ready(); return pin; endfunction
function automatic logic idle(); return st.busy; endfunction
always_ff @(posedge clk_b or negedge rst_n)
    if(!rst_n) begin {reset} end
    else begin st.pin<=sel; st.req<=s0; st.busy<=tick; st.v[0]<=sel; st.v[1]<=tick; end
always_ff @(posedge clk_b) begin
    tick<=~tick; pin<=sel; s0<=valid; s1<={second}; s2<=st.req; {load}
end
""", "--sync-stages", stages)
                row, = (c for c in rows if (c["source"], c["dest"]) == ("top.src", "top.q"))
                with self.subTest(reset=reset, load=load, stages=stages):
                    self.assertEqual(row["sync_type"] == "mux_sync", accepted, row)

    def test_reset_of_a_whole_struct(self):
        """`st<='0` makes a flop of all of st. What a field loads is in a flop of its own all the same."""
        first = ("top.x", "top.st.a", "INFO", "Ac_cdc01")
        joined = [("top.s1", "top.a1", "CAUTION", "Ac_cdc03"), ("top.s2", "top.b1", "CAUTION", "Ac_cdc03")]
        apart = [("top.s1", "top.a1", "INFO", "Ac_cdc01"), ("top.s2", "top.b1", "INFO", "Ac_cdc01")]
        for loads, clock, use, expected in (
                ("st.a<=a2; st.b<=b2;", "clk_b", "q<=st.a & st.b;", joined),
                ("st.a<=a2; st.b<=b2;", "clk_b", "q<=^st;", joined),
                ("st.a<=a2; st.b<=b2;", "clk_b", "q<=st.a; keep<=st.b;", apart),
                ("st.a<=x; st.b<=st.a;", "clk_b", "q<=st.b;", [*apart, first]),
                ("st.a<=d; st.b<=e;", "clk_a", "q<=st.a;", [*apart, ("top.st.a", "top.q", "VIOLATION", "Ac_cdc01")]),
                # Only the reset writes st.b.
                ("st.a<=d;", "clk_a", "q<=st.b;", [*apart, ("top.st", "top.q", "VIOLATION", "Ac_cdc01")])):
            for fields in ("logic a, b;", "logic [2:0] c; logic a, b;"):
                for reset in ("st<='0;", "begin st.a<=0; st.b<=0; end"):
                    if "st.b" not in loads and reset.startswith("begin"):
                        continue
                    rows = self.run_cdc(self.pair(f"""
struct packed {{{fields}}} st;
logic x, keep;
always_ff @(posedge clk_a) x<=sel;
always_ff @(posedge {clock} or negedge rst_n) if(!rst_n) {reset} else begin {loads} end
always_ff @(posedge clk_b) begin {use} end
"""), extended=False)
                    with self.subTest(loads=loads, use=use, fields=fields, reset=reset):
                        self.assertEqual(sorted((c["source"], c["dest"], c["category"], c["rule"]) for c in rows
                                                if c["rule"] != "Ac_cdc12"), sorted(expected))

    def test_registers_of_two_blocks_with_one_path(self):
        """The crossings cannot tell them apart. A raw capture among them is no settled signal all the same."""
        for statement, term, accepted in (
                ("logic t; t<=far;", "t", False),
                ("logic t; if(far) t<=v1;", "t", False),
                ("logic [1:0] t; t<={t[0],far};", "t[0]", False),
                ("logic [1:0] t; t<={t[0],far};", "t[1]", True),
                ("logic [1:0] t; if(far) t<={t[0],v1};", "t[1]", False)):
            rows = self.run_cdc(self.held("v2") + f"""
logic far;
always_ff @(posedge clk_a) far<=sel;
always_ff @(posedge clk_b) begin v1<=valid; v2<=v1; end
always_ff @(posedge clk_b) begin : one logic t; t<=v2; r<=t; end
always_ff @(posedge clk_b) begin : two {statement} if(v2 && {term}) q<=src; end
""")
            row, = (c for c in rows if (c["source"], c["dest"]) == ("top.src", "top.q"))
            with self.subTest(statement=statement, term=term):
                self.assertEqual(row["sync_type"] == "mux_sync", accepted, row)

    def test_sgdc_pairwise_exception_cannot_be_bridged(self):
        text = self.separate + "clock -name sel -domain D -period 10 -tag X\n"
        body = """
logic s,m,n,t;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_a) t<=e;
always_ff @(posedge clk_b) m<=s;
always_ff @(posedge sel) n<=m;
always_ff @(posedge clk_c) q<=n;
"""
        for extended in (False, True):
            rows = self.run_cdc(body, "--sync-stages", "3", sgdc=text, extended=extended)
            first, = (row for row in rows if row["dest"] == "top.m")
            self.assertEqual((first.get("sync_stages"), first["category"]), (2, "VIOLATION"))
            gated = body.replace("q<=n;", "if(n) q<=t;")
            rows = self.run_cdc(gated, sgdc=text, extended=extended)
            gate, = (row for row in rows if row["dest"] == "top.q")
            self.assertEqual((gate["category"], gate["sync_type"]), ("VIOLATION", "none"))

    def test_sgdc_three_duplicate_chains(self):
        body = """
logic s,b1,b2,c1,c2,x1,x2;
always_ff @(posedge clk_a) s<=d;
always_ff @(posedge clk_b) begin b1<=s; b2<=b1; end
always_ff @(posedge clk_c) begin c1<=s; c2<=c1; end
always_ff @(posedge sel) begin x1<=s; x2<=x1; end
assign q=b2|c2|x2;
"""
        for text, count in ((self.shared, 3), (self.separate, 2)):
            rows = self.run_cdc(body, sgdc=text + "clock -name sel -domain D -period 10 -tag X\n")
            self.assertEqual(len(rows), 3)
            for row in rows:
                self.assertIn(f"duplicate=top.s[0] chains={count}", row["rationale"])

    def test_same_domain_pair_is_insufficient(self):
        case = self.pair("always_ff @(posedge clk_b) q <= a2;")
        self.assertEqual([c["category"] for c in self.run_cdc(case)], ["INFO", "INFO"])
        self.assertEqual([c["rule"] for c in self.run_cdc(case, extended=False)],
                         ["Ac_cdc01", "Ac_cdc01"])

    def test_csr_read_lanes_have_independent_address_labels(self):
        root = Path(__file__).resolve().parents[1] / "bench/cdc_structural/reconvergence"
        with (root / "csr_pair.csv").open() as labels:
            cases = list(csv.DictReader(labels))
        self.assertEqual([(int(x["pair"]), int(x["merge"])) for x in cases],
                         list(itertools.product(range(4), range(2))))
        for label in cases:
            joined = bool(int(label["expected_join"]))
            for extra in ([], ["--extended-checks"]):
                with self.subTest(label=label, flags=extra), tempfile.TemporaryDirectory() as out:
                    cmd = [BINARY, "cdc", "--top", "dut", root / "csr_pair.sv",
                           "-G", "PAIR=" + label["pair"], "-G", "MERGE=" + label["merge"],
                           "--strict", "--format", "json", "-q", "-o", out, *extra]
                    proc = subprocess.run(cmd, capture_output=True, check=False, text=True, timeout=300)
                    self.assertIn(proc.returncode, range(255), proc.stderr)
                    rows = json.loads(Path(out, "cdc_report.json").read_text())["crossings"]
                    self.assertCountEqual([(r["source"], r["dest"]) for r in rows],
                                          [("dut.tx_a", "dut.meta_a"), ("dut.tx_b", "dut.meta_b")])
                    for row in rows:
                        expected = ("Ac_cdc03", "CAUTION") if joined else ("Ac_cdc01", "INFO")
                        self.assertEqual((row["rule"], row["category"]), expected)
                        self.assertEqual(row["sync_type"], "two_ff")
                        self.assertEqual("join=dut.rdata[0]" in row["rationale"], joined)
                    self.assertEqual(proc.returncode, 2 if joined else 0)

    def test_csr_exclusion_requires_independent_exact_decode_and_no_later_join(self):
        base = """
wire [2:0] addr = {d,e,sel};
wire hit0 = addr == 3'b001;
wire hit1 = addr == 3'b110;
logic data, word;
always_comb begin
    data = '0;
    unique case (1'b1)
        hit0: data = a2;
        hit1: data = b2;
        default: data = '1;
    endcase
end
always_ff @(posedge clk_b) begin
    word <= data;
    q <= word;
end
"""
        for before, after, expected in (
            ("", "", None),
            ("q <= word", "q <= word ^ a2", "q"),
            ("q <= word", "if (b2) q <= word", "q"),
            ("data = a2", "data = a2 ^ b2", "word"),
            ("data = b2", "data = b2 ^ delay", "word"),
            ("{d,e,sel}", "{d,e,a2}", "word"),
            ("{d,e,sel}", "{d,b2,sel}", "word"),
            ("{d,e,sel}", "{d,e,delay}", "word"),
            ("{d,e,sel}", "{d,1'bx,sel}", "word"),
            ("{d,e,sel}", "{d,e,1'bz}", "word"),
            ("addr == 3'b110", "addr == 3'b001", "word"),
            ("addr == 3'b110", "addr[2:1] == 2'b00", "word"),
            ("word <= data", "if (a2) word <= data", "word"),
            ("word <= data", "word <= data ^ a2", "word"),
        ):
            with self.subTest(after=after):
                body = base.replace(before, after)
                if "delay" in after:
                    body += "always_ff @(posedge clk_b) delay <= a2;"
                rows = self.run_cdc(self.pair(body))
                self.assertEqual([r["rule"] for r in rows], ["Ac_cdc03" if expected else "Ac_cdc01"] * 2)
                if expected:
                    for row in rows:
                        self.assertIn(f"join=top.{expected}[0]", row["rationale"])

    def test_actual_join(self):
        for clock in ("clk_a", "clk_c"):
            for piped in (False, True):
                with self.subTest(clock=clock, piped=piped):
                    sink = "always_ff @(posedge clk_b) q <= a2 & b2;"
                    if piped:
                        sink = "always_ff @(posedge clk_b) delay <= a2; " + sink.replace("a2", "delay")
                    rows = self.run_cdc(self.pair(sink, clock=clock))
                    if clock != "clk_a":
                        # Asynchronous launch domains (clk_a, clk_c) join
                        # in clk_b: no common-launch coherence to lose.
                        self.assertEqual([(c["category"], c["rule"]) for c in rows],
                                         [("INFO", "Ac_cdc01"), ("INFO", "Ac_cdc01")])
                        continue
                    self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
                    for row in rows:
                        self.assertEqual(row["category"], "CAUTION")
                        self.assertIn("join=top.q", row["rationale"])
                        self.assertIn("clk_a", row["rationale"])
                        self.assertIn(clock, row["rationale"])
                        self.assertIn("depths=3,2" if piped else "depths=2,2", row["rationale"])

    def test_combined_sources_share_one_capture(self):
        for chain in ("logic m,p; always_ff @(posedge clk_b) begin m<=combined; p<=m; end assign q=p;",
                      "logic m,p; always_ff @(posedge clk_b) begin m<=combined; p<=m; q<=p; end",
                      "logic [1:0] m; always_ff @(posedge clk_b) m<={m[0],combined}; assign q=m[1];"):
            with self.subTest(chain=chain):
                rows = self.run_cdc("""
logic a,b;
wire combined=a^b;
always_ff @(posedge clk_a) begin a<=d; b<=e; end
""" + chain)
                self.assertEqual([c["rule"] for c in rows], ["Ac_cdc02", "Ac_cdc02"])
                for row in rows:
                    self.assertNotIn("Independent synchronizers", row["rationale"])

    def test_first_stage_binary_logic_is_independent_of_wire_alias(self):
        body = """
logic a,b,m,p;
always_ff @(posedge clk_a) a<=d;
always_ff @(posedge OTHER) b<=e;
wire combined=a^b;
always_ff @(posedge clk_b) begin m<=EXPR; p<=m; q<=p; end
"""
        for extended in (True, False):
            for other in ("clk_a", "clk_b", "clk_c"):
                for expr in ("combined", "a^b"):
                    with self.subTest(extended=extended, other=other, expr=expr):
                        rows = self.run_cdc(body.replace("OTHER", other).replace("EXPR", expr), extended=extended)
                        row, = (r for r in rows if r["source"] == "top.a")
                        self.assertEqual((row["category"], row["rule"], row["sync_type"]),
                                         ("CAUTION", "Ac_cdc02", "three_ff") if other == "clk_a"
                                         else ("VIOLATION", "Ac_cdc01", "none"))

    def test_indexed_pattern_routes_in_declaration_order(self):
        for bus, low in (("wire [3:0] bus", 0), ("wire [0:3] bus", 0), ("wire [7:4] bus", 4), ("wire [4:7] bus", 4),
                         ("wire bus [3:0]", 0), ("wire bus [4:7]", 4), ("byte bus", 0)):
            for extended in (False, True):
                with self.subTest(bus=bus, extended=extended):
                    rows = self.run_cdc(f"""
logic a,b;
always_ff @(posedge clk_a) begin a<=d; b<=e; end
{bus};
assign bus='{{default:b, {low}:a}};
always_ff @(posedge clk_b) begin q<=bus[{low}]; r<=bus[{low+3}]; end
""", extended=extended)
                    self.assertEqual([(c["source"], c["dest"]) for c in rows],
                                     [("top.a", "top.q"), ("top.b", "top.r")])

    def test_shared_alias_preserves_each_consumers_bit_mapping(self):
        for extended in (False, True):
            for reverse in (False, True):
                with self.subTest(extended=extended, reverse=reverse):
                    loads = ["m <= bus;", "n <= {bus[0], bus[1]};"]
                    if reverse:
                        loads.reverse()
                    rows = self.run_cdc("""
logic a, b;
logic [1:0] m, n;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
wire [1:0] pair = {a, b};
wire [1:0] link = pair;
wire [1:0] bus = link;
always_ff @(posedge clk_b) begin
""" + "\n".join(loads) + """
    q <= m[0];
    r <= n[0];
end
""", extended=extended)
                    synced = {(c["source"], c["dest"]) for c in rows if c["sync_type"] == "two_ff"}
                    self.assertEqual(synced, {("top.b", "top.m"), ("top.a", "top.n")})

    def test_packed_mux_preserves_selected_lanes_and_all_controls(self):
        body = """
typedef struct packed {logic high, low;} packet_t;
logic a,b,c,f,choose;
packet_t p,other,bus;
logic [1:0] g;
always_ff @(posedge clk_a) begin
  a<=d; b<=e; c<=!d; f<=!e; choose<=sel;
end
assign p={a,b};
assign g={c,f};
assign other={c,f};
assign bus=EXPR;
always_ff @(posedge clk_b) q<=bus.FIELD;
"""
        for expr, field, expected in (
            ("choose ? p : g", "low", {"choose", "b", "f"}),
            ("choose ? p : g", "high", {"choose", "a", "c"}),
            ("choose ? g : p", "low", {"choose", "b", "f"}),
            ("{a,choose} ? p : g", "low", {"choose", "a", "b", "f"}),
            ("choose ? p : other", "low", {"choose", "b", "f"}),
            ("choose ? {b,a} : g", "low", {"choose", "a", "f"}),
            ("choose ? (p+g) : 2'b0", "low", {"choose", "b", "f"}),
            ("choose ? (p+g) : 2'b0", "high", {"choose", "a", "b", "c", "f"}),
            ("choose ? $signed(b) : 2'sd0", "high", {"choose", "b"}),
        ):
            for extended in (False, True):
                with self.subTest(expr=expr, field=field, extended=extended):
                    rtl = body.replace("EXPR", expr).replace("FIELD", field)
                    rows = self.run_cdc(rtl, extended=extended)
                    self.assertCountEqual([(r["source"], r["category"]) for r in rows],
                                          [("top." + s, "VIOLATION") for s in expected])

        # The mux is still logic before a chain, and its select is still asynchronous.
        chain = body.replace("EXPR", "choose ? p : g").replace("FIELD", "low")
        chain = chain.replace("q<=bus.low;", "begin first<=bus.low; q<=first; end")
        for extended in (False, True):
            rows = self.run_cdc("logic first;" + chain, extended=extended)
            self.assertCountEqual([(r["source"], r["rule"], r["category"]) for r in rows],
                                  [("top.choose", "Ac_cdc01", "VIOLATION"),
                                   ("top.b", "Ac_cdc02", "CAUTION"), ("top.f", "Ac_cdc02", "CAUTION")])

    def test_packed_capture_join_requires_distinct_lanes(self):
        for load, joined in (("{1'b0,a^b}", False), ("{a,b}", True)):
            with self.subTest(load=load):
                rows = self.run_cdc(f"""
logic a,b;
logic [1:0] m,p;
wire [1:0] combined = {load};
always_ff @(posedge clk_a) begin a<=d; b<=e; end
always_ff @(posedge clk_b) begin
    m<=combined;
    p<={{m[0],m[1]}};
    q<=p[0]^p[1];
end
""")
                self.assertEqual(len(rows), 2)
                for row in rows:
                    self.assertEqual("join=top.q" in row["rationale"], joined, row)

    def test_duplicate_is_separate_from_join(self):
        for expression in ("a2", "a2 ^ b2"):
            with self.subTest(expression=expression):
                case = self.pair(f"always_ff @(posedge clk_b) q <= {expression};", second="s1")
                rows = self.run_cdc(case)
                self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
                for row in rows:
                    self.assertIn("duplicate=top.s1[0]", row["rationale"])
                    self.assertIn("chains=2", row["rationale"])
                    self.assertEqual("join=top.q" in row["rationale"], expression != "a2")

    def test_name_does_not_prove_gray_encoding(self):
        for name in ("gray_q", "gry_code"):
            case = f"""
logic [1:0] {name}, first, last;
always_ff @(posedge clk_a) {name} <= {{e,d}};
always_ff @(posedge clk_b) first <= {name};
always_ff @(posedge clk_b) last <= first;
assign {{q,r}} = last;
"""
            self.assertEqual([c["category"] for c in self.run_cdc(case, extended=False)], ["CAUTION"])
            rows = self.run_cdc(case)
            self.assertEqual([c["rule"] for c in rows], ["Ac_cdc04"])
            self.assertEqual(rows[0]["category"], "CAUTION")

    def test_binary_counter_cannot_claim_gray_by_name(self):
        case = """
logic [3:0] wptr_gray, first, last;
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) wptr_gray <= 0; else wptr_gray <= wptr_gray + 1'b1;
always_ff @(posedge clk_b) begin first <= wptr_gray; last <= first; end
assign q = |last;
"""
        for extended in (False, True):
            row, = self.run_cdc(case, extended=extended)
            self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc04"))

    def test_packed_bits_are_not_a_join(self):
        for packed, load in (("logic [1:0] bundle;", "bundle <= {a2,b2};"),
                             ("typedef struct packed {logic a,b;} pair_t; pair_t bundle;",
                              "bundle.a <= a2; bundle.b <= b2;")):
            with self.subTest(load=load):
                rows = self.run_cdc(self.pair(packed + " always_ff @(posedge clk_b) begin " +
                                              load + " q <= bundle[0]; end"))
                self.assertEqual([c["category"] for c in rows], ["INFO", "INFO"])
                joined = self.run_cdc(self.pair(packed + " always_ff @(posedge clk_b) begin " +
                                                load + " q <= bundle[0] ^ bundle[1]; end"))
                self.assertEqual([c["rule"] for c in joined], ["Ac_cdc03", "Ac_cdc03"])
                for row in joined:
                    self.assertIn("join=top.q", row["rationale"])

    def test_duplicate_uses_actual_bit(self):
        template = """
logic [1:0] payload;
logic a1,b1;
always_ff @(posedge clk_a) payload <= {e,d};
always_ff @(posedge clk_b) begin
   a1 <= payload[1]; q <= a1;
   b1 <= payload[1]; r <= b1;
end
"""
        rows = self.run_cdc(template)
        self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
        for row in rows:
            self.assertIn("duplicate=top.payload[1]", row["rationale"])

    def test_split_bus_and_single_bit(self):
        case = """
logic [1:0] payload;
logic a1,b1;
always_ff @(posedge clk_a) payload <= {e,d};
always_ff @(posedge clk_b) begin
   a1 <= payload[1]; q <= a1;
   b1 <= payload[0]; r <= b1;
end
"""
        scalar = case.replace("b1 <= payload[0]", "b1 <= 1'b0")
        self.assertEqual([c["category"] for c in self.run_cdc(scalar)], ["INFO"])
        rows = self.run_cdc(case)
        self.assertEqual([c["rule"] for c in rows], ["Ac_cdc04", "Ac_cdc04"])
        for row in rows:
            self.assertNotIn("duplicate=", row["rationale"])
            self.assertIn("bus=top.payload", row["rationale"])
            self.assertIn("chains=2", row["rationale"])
            bit = int(row["dest"] == "top.a1")
            self.assertIn(f"top.payload[{bit}] -> {row['dest']}[0]", row["rationale"])

    def test_output_join(self):
        for expression in ("a2", "a2 ^ b2"):
            case = self.pair(f"assign q = {expression};")
            rows = self.run_cdc(case)
            self.assertEqual([c["category"] for c in rows],
                             ["INFO", "INFO"] if expression == "a2" else ["CAUTION", "CAUTION"])
            if expression != "a2":
                for row in rows:
                    self.assertIn("join=top.q[0]", row["rationale"])
                    self.assertIn("op=^", row["rationale"])

    def test_glitch_evidence_preserves_unsafe_capture(self):
        for target in ("q <= s1 ? d : e;", "if(s1) q <= d; else q <= e;"):
            with self.subTest(target=target):
                rows = self.run_cdc("logic s1; always_ff @(posedge clk_a) s1 <= sel; " +
                                    "always_ff @(posedge clk_b) " + target)
                self.assertEqual([(c["rule"], c["category"]) for c in rows],
                                 [("Ac_cdc01", "VIOLATION")])
                self.assertIn("mux-select=top.s1", rows[0]["rationale"])

    def test_guard_and_read_index_share_a_control_path(self):
        rows = self.run_cdc("""
logic s1;
wire [1:0] data = {d, e};
always_ff @(posedge clk_a) s1 <= sel;
always_ff @(posedge clk_b) if (s1) q <= data[s1];
""")
        row, = rows
        self.assertEqual(row["category"], "VIOLATION")
        self.assertIn("reconvergent-source=top.s1", row["rationale"])
        self.assertIn("mux-select=top.s1", row["rationale"])

    def test_glitch_repeated_path(self):
        for other in ("s1", "d"):
            with self.subTest(other=other):
                rows = self.run_cdc(f"""
logic s1,first;
always_ff @(posedge clk_a) s1 <= d;
wire left = s1 & e;
wire right = {other} & sel;
wire merged = left ^ right;
always_ff @(posedge clk_b) first <= merged;
always_ff @(posedge clk_b) q <= first;
""")
                self.assertEqual([c["rule"] for c in rows], ["Ac_cdc02"])
                self.assertEqual("reconvergent-source=top.s1" in rows[0]["rationale"], other == "s1")
                self.assertIn("op=^", rows[0]["rationale"])

    def test_visible_copy_inside_registered_cell_can_rejoin_control(self):
        cell = """
module sync_2ff(input logic clk, a, b, output logic z);
logic m;
always_ff @(posedge clk) begin m <= a ^ b; z <= COPY; end
endmodule
"""
        body = """
logic a,b,v,v1,v2,z;
always_ff @(posedge clk_a) a<=d;
always_ff @(posedge clk_c) begin v<=sel; b<=e; end
sync_2ff u(clk_b,a,b,z);
always_ff @(posedge clk_b) begin
    v1 <= v; v2 <= v1;
    if (v2) q <= DATA;
end
"""
        for copy, data in (("m", "z"), ("m", "d"), ("1'b0", "z")):
            with self.subTest(copy=copy, data=data):
                rows = self.run_cdc(body.replace("DATA", data), extra=cell.replace("COPY", copy))
                valid, = (r for r in rows if r["source"] == "top.v")
                join = copy == "m" and data == "z"
                self.assertEqual(valid["rule"], "Ac_cdc03" if join else "Ac_cdc01")
                self.assertEqual("join=top.q[0]" in valid["rationale"], join)
                if join:
                    self.assertIn("roles=data,control", valid["rationale"])
                    data_inputs = [r for r in rows if r["dest"] == "top.u.m"]
                    self.assertEqual(len(data_inputs), 2)
                    for row in data_inputs:
                        self.assertEqual((row["sync_type"], row["rule"]), ("sync_cell", "Ac_cdc02"))
                        self.assertIn("join=top.q", row["rationale"])

    def test_control_joins_data(self):
        case = self.pair("always_ff @(posedge clk_b) if (a2) q <= b2;")
        rows = self.run_cdc(case)
        self.assertEqual([c["rule"] for c in rows], ["Ac_cdc03", "Ac_cdc03"])
        for row in rows:
            self.assertIn("join=top.q", row["rationale"])
            self.assertIn("roles=control,data", row["rationale"])

    def test_encoding_does_not_excuse_duplicating_a_bit(self):
        gray = """
logic [3:0] counter, g;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) counter <= 0; else counter <= counter + 1'b1;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= 0; else g <= counter ^ (counter >> 1);
"""
        johnson = """
logic [3:0] g;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) g <= 0; else g <= {g[2:0],~g[3]};
"""
        stages = """
logic a1,a2,b1,b2,c1;
always_ff @(posedge clk_b) begin
   a1 <= g[0]; a2 <= a1;
   b1 <= g[1]; b2 <= b1;
   c1 <= g[2]; r <= c1;
   q <= a2 & b2;
end
"""
        for driver in (gray, johnson):
            with self.subTest(driver=driver):
                rows = self.run_cdc(driver + stages)
                self.assertEqual([c["category"] for c in rows], ["INFO"] * 3)
                dup = self.run_cdc(driver + stages.replace("b1 <= g[1]", "b1 <= g[0]"))
                self.assertEqual([c["rule"] for c in dup], ["Ac_cdc03", "Ac_cdc03", "Ac_cdc01"])

    def test_bus_control_role(self):
        for stmt in ("q <= last[0];", "if (last[0]) q <= d;"):
            case = f"""
logic [1:0] payload, first, last;
always_ff @(posedge clk_a) payload <= {{e,d}};
always_ff @(posedge clk_b) begin
    first <= payload;
    last <= first;
    {stmt}
end
"""
            row, = self.run_cdc(case)
            self.assertEqual(row["rule"], "Ac_cdc04")
            self.assertEqual("control-use=top.q[0]" in row["rationale"], stmt.startswith("if"))

    def test_folded_selector_and_reduction(self):
        for stmt in ("always_ff @(posedge clk_b) q <= 1'b1 ? a2 : b2;",
                     "wire w = 1'b0 ? a2 : b2; always_ff @(posedge clk_b) q <= w;"):
            with self.subTest(stmt=stmt):
                self.assertEqual([c["category"] for c in self.run_cdc(self.pair(stmt))],
                                 ["INFO", "INFO"])
        case = self.pair("logic [1:0] bundle; always_ff @(posedge clk_b) begin " +
                         "bundle <= {a2,b2}; q <= |bundle; end")
        for row in self.run_cdc(case):
            self.assertIn("op=|", row["rationale"])

    def test_verified_vector_encoding(self):
        for step in (1, 2):
            with self.subTest(step=step):
                case = f"""
logic [3:0] b, enc, first, last;
always_ff @(posedge clk_a or negedge rst_n)
   if (!rst_n) begin b <= 0; enc <= 0; end
   else begin b <= b + {step}; enc <= b ^ (b >> 1); end
always_ff @(posedge clk_b) first <= enc;
always_ff @(posedge clk_b) last <= first;
assign q = |last;
"""
                row, = self.run_cdc(case)
                self.assertEqual(row["category"], "INFO" if step == 1 else "CAUTION")
                self.assertEqual("encoding=gray" in row["rationale"], step == 1)

    def test_structural_review_pairs(self):
        root = Path(__file__).resolve().parents[1] / "bench/cdc_structural"
        rules = json.loads((root / "mapping.json").read_text())
        self.check_structural_pairs(root, root / "clocks.sdc", rules, 12)

    def test_cyclic_bus_pairs(self):
        root = Path(__file__).resolve().parents[1] / "bench/cdc_structural"
        rule = json.loads((root / "mapping.json").read_text())["bus"]
        self.check_structural_pairs(root / "rings", root / "clocks.sdc",
                                    dict.fromkeys(("folded", "twisted", "fsm"), rule), 8)

    def check_structural_pairs(self, root, clocks, rules, count):
        cases = [json.loads(line) for line in (root / "labels.jsonl").read_text().splitlines()]
        self.assertEqual(len({case["id"] for case in cases}), 2 * count)
        pairs = {}
        for case in cases:
            name = case["id"]
            with self.subTest(case=name, family=case["family"]):
                path = root / "rtl" / (name + ".sv")
                self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), case["sha256"])
                pairs.setdefault(case["pair"], []).append(case["positive"])
                with tempfile.TemporaryDirectory() as tmp:
                    cmd = [BINARY, "cdc", "--top", "dut", "--sdc", clocks, "--extended-checks",
                           "--sync-stages", "2", "--strict", "--format", "json", "-o", tmp, "-q", path]
                    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
                    self.assertIn(proc.returncode, range(255), proc.stderr)
                    report = json.loads(Path(tmp, "cdc_report.json").read_text())
                target = [r for r in report["crossings"] if r["source"] == "dut.tx" and r["dest"] == "dut.meta"
                          and r["source_domain"] == "clk_a" and r["dest_domain"] == "clk_b"]
                self.assertTrue(target, "Missing endpoint")
                self.assertEqual(report["summary"]["waived"], 0)
                alerts = {r["rule"] for r in target if r["category"] in ("VIOLATION", "CAUTION")}
                self.assertEqual(bool(alerts.intersection(rules[case["family"]]["svlens"])), bool(case["positive"]))
        self.assertEqual(len(pairs), count)
        for labels in pairs.values():
            self.assertCountEqual(labels, [0, 1])

    def test_gray_state_machine_checks_every_enabled_successor(self):
        # 0 -> 2 -> 3 -> 7 -> 6 -> 4 -> 0. States 1 and 5 are unreachable.
        case = """
logic [2:0] tx, meta, settled, nxt;
always_comb case (tx)
    0: nxt = 2;
    2: nxt = 3;
    3: nxt = 7;
    7: nxt = 6;
    6: nxt = 4;
    4: nxt = 0;
    default: nxt = 7;
endcase
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) tx <= 0; else if (d) tx <= nxt;
always_ff @(posedge clk_b) begin meta <= tx; settled <= meta; end
assign q = ^settled;
"""
        for was, now in (("4: nxt = 0", "4: nxt = 0"), ("4: nxt = 0", "4: nxt = 3"),
                         ("2: nxt = 3", "2: nxt = sel ? 7 : 3"), ("tx <= 0", "tx <= 1"),
                         ("tx <= nxt", "tx <= sel ? 0 : nxt"), ("6: nxt = 4", "6: nxt = 7")):
            with self.subTest(now=now):
                row, = self.run_cdc(case.replace(was, now))
                if was == now:
                    self.assertEqual(row["category"], "INFO")
                    self.assertIn("gray_ring=6", row["rationale"])
                else:
                    self.assertEqual(row["rule"], "Ac_cdc04")

    def test_short_gray_ring_requires_a_closed_one_bit_cycle(self):
        # A six-entry table with an unreachable tail. Only reachable codes
        # matter, but the last to first transition and reset must be checked.
        body = """
logic [2:0] slot, tx, meta, settled;
wire [2:0] offset = slot + 3'd1;
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin slot <= 0; tx <= 0; end
    else begin
        if (d) slot <= slot == 5 ? 0 : slot + 1'b1;
        tx <= (offset ^ (offset >> 1)) ^ 3'd1;
    end
always_ff @(posedge clk_b) begin meta <= tx; settled <= meta; end
assign q = ^settled;
"""
        for extended in (False, True):
            for name, design in (
                ("ring", body),
                ("bad wrap", body.replace("(offset ^ (offset >> 1)) ^ 3'd1", "slot ^ (slot >> 1)")),
                ("wrong reset", body.replace("tx <= 0", "tx <= 3")),
                ("illegal slot", body.replace("slot <= 0", "slot <= 6")),
                ("skip", body.replace("slot + 1'b1", "slot + 2")),
                ("early clear", body.replace("slot == 5", "sel || slot == 5")),
                ("independent enable", body.replace("tx <= (offset", "if (e) tx <= (offset")),
                ("no reset", body.replace(" or negedge rst_n", "").replace("if (!rst_n)", "if (1'b0)")),
            ):
                with self.subTest(name=name, extended=extended):
                    rows = self.run_cdc(design, extended=extended)
                    row, = (x for x in rows if x["dest"] == "top.meta")
                    if name == "ring":
                        self.assertEqual(row["category"], "INFO")
                        self.assertEqual(row["rationale"].count("gray_ring=6"), 1)
                        self.assertNotEqual(row["sync_type"], "async_fifo")
                    else:
                        self.assertEqual(row["rule"], "Ac_cdc04")
            rows = self.run_cdc(body, "--sync-stages", "3", extended=extended)
            self.assertTrue(any(x["category"] == "VIOLATION" for x in rows))

    def test_gray_lanes_must_arrive_at_the_same_depth(self):
        # In 0,2,3,7,6,4 the predicate bit 0 AND NOT bit 1 is always
        # false. Sampling 0 then 3 can make it true across two stages.
        case = """
logic [2:0] slot, tx, meta, settled, piped;
wire [2:0] offset = slot + 3'd1;
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin slot <= 0; tx <= 0; end
    else begin
        if (d) slot <= slot == 5 ? 0 : slot + 1'b1;
        tx <= (offset ^ (offset >> 1)) ^ 3'd1;
    end
always_ff @(posedge clk_b) begin
    meta <= tx;
    settled <= meta;
    piped <= settled;
    q <= settled[0] & ~piped[1];
end
"""
        for extended in (False, True):
            for rhs, expect in (("piped[1]", True), ("settled[1]", False), ("piped[0]", False)):
                with self.subTest(extended=extended, rhs=rhs):
                    rows = self.run_cdc(case.replace("piped[1]", rhs), extended=extended)
                    joins = [r for r in rows if r["rule"] == "Ac_cdc03"]
                    self.assertEqual(len(joins), int(expect))
                    if expect:
                        self.assertEqual(joins[0]["path"], ["top.meta[0]", "top.meta[1]", "top.q"])
                        self.assertIn("depths=2,3", joins[0]["rationale"])

    def test_gray_table_bit_order(self):
        # A permutation preserves every transition, including wraparound. A
        # matching table alone does not prove that the counter takes unit steps.
        for order in itertools.permutations(range(3)):
            codes = [sum((((i ^ (i >> 1)) >> b) & 1) << j for j, b in enumerate(order))
                     for i in range(8)]
            for table, step, initial, safe in (
                    (codes, 1, 0, True),
                    (codes[:-1] + [7], 1, 0, False),
                    (codes, 2, 0, False),
                    (codes, 1, 7, False)):
                with self.subTest(order=order, table=table, step=step, initial=initial):
                    items = "\n".join(f"3'd{i}: enc = 3'd{v};" for i, v in enumerate(table))
                    case = f"""
logic [2:0] b, enc, tx, first, last;
always_comb case (b)
    {items}
    default: enc = '0;
endcase
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin b <= 0; tx <= {initial}; end
    else begin b <= b + {step}; tx <= enc; end
always_ff @(posedge clk_b) begin first <= tx; last <= first; end
assign q = |last;
"""
                    row, = self.run_cdc(case)
                    if safe:
                        self.assertEqual(row["category"], "INFO")
                        self.assertIn("encoding=gray", row["rationale"])
                    else:
                        self.assertEqual(row["rule"], "Ac_cdc04")

    def test_gray_encoder_requires_shared_reset_and_clock(self):
        for reset, active, valid in (("negedge rst_n", "!rst_n", True),
                                     ("negedge rst_copy_n", "!rst_copy_n", True),
                                     ("posedge rst_inv", "rst_inv", True),
                                     ("negedge rst_b_n", "!rst_b_n", False),
                                     ("posedge rst_n", "rst_n", False)):
            case = f"""
logic [3:0] b, gray_q, first, last;
wire rst_b_n = sel;
wire rst_copy_n = rst_n;
wire rst_inv;
assign rst_inv = ~rst_n;
always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) b <= 0; else b <= b + 1'b1;
always_ff @(posedge clk_c or {reset})
    if ({active}) gray_q <= 0; else gray_q <= b ^ (b >> 1);
always_ff @(posedge clk_a) begin first <= gray_q; last <= first; end
assign q = |last;
"""
            for extended in (False, True):
                for clocks, sgdc in (("clk_b", ""), ("clk_c", self.shared), ("clk_c", self.separate)):
                    with self.subTest(reset=reset, clocks=clocks, sgdc=sgdc, extended=extended):
                        rows = self.run_cdc(case.replace("clk_c", clocks), sgdc=sgdc, extended=extended)
                        row, = (c for c in rows if c["dest"] == "top.first")
                        if valid and sgdc != self.separate:
                            self.assertEqual(row["category"], "INFO")
                        else:
                            self.assertEqual(row["rule"], "Ac_cdc04")

    def test_hierarchy_feedback_and_short_chain(self):
        extra = """
module receiver(input logic clk, input logic [1:0] lanes, output logic z);
  logic held;
  always_ff @(posedge clk) begin
    held <= z | lanes[1];
    z <= held & lanes[0];
  end
endmodule
"""
        case = self.pair("receiver child(clk_b, {a2, b2}, q);")
        rows = self.run_cdc(case, "--sync-stages", "3", extra=extra)
        self.assertEqual([c["category"] for c in rows], ["VIOLATION", "VIOLATION"])
        for row in rows:
            self.assertIn("join=top.child.z[0]", row["rationale"])
            self.assertIn("depths=3,2", row["rationale"])
        isolated = self.run_cdc(case, extra=extra.replace("held & lanes[0]", "held"))
        self.assertEqual([c["category"] for c in isolated], ["INFO", "INFO"])

    def test_second_stage_lane_tracking(self):
        case = """
logic [3:0] payload, first, second;
always_ff @(posedge clk_a) payload <= {d,e,sel,d};
always_ff @(posedge clk_b) begin first <= payload; second <= first; end
assign {q,r} = second[2:1];
"""
        row, = self.run_cdc(case)
        self.assertEqual(row["rule"], "Ac_cdc04")
        self.assertIn("top.payload[3:0] -> top.first[3:0] -> top.second[3:0]", row["rationale"])

    def test_unused_first_stage_bits(self):
        case = """
logic [1:0] payload, first;
always_ff @(posedge clk_a) payload <= {d,e};
always_ff @(posedge clk_b) begin first <= payload; q <= first[1]; end
"""
        row, = self.run_cdc(case)
        self.assertEqual(row["category"], "INFO")
        self.assertIn("top.payload[1] -> top.first[1] -> top.q[0]", row["rationale"])

    def test_shift_register_output_taps(self):
        for decl, expr, bits in (
                ('[2:0]', '{m[1:0],s}', (0, 1, 2)),
                ('[2:0]', '{s,m[2:1]}', (2, 1, 0)),
                ('[0:2]', '{m[1:2],s}', (2, 1, 0))):
            for tap, category in ((f'm[{bits[0]}]', 'VIOLATION'), (f'm[{bits[1]}]', 'INFO'),
                                  (f'm[{bits[2]}]', 'INFO'), ('^m', 'VIOLATION')):
                for extended in (False, True):
                    with self.subTest(decl=decl, expr=expr, tap=tap, extended=extended):
                        row, = self.run_cdc(f"""
logic s;
logic {decl} m;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) m <= {expr};
assign q = {tap};
""", extended=extended)
                        self.assertEqual(row['category'], category)
                        if category == 'VIOLATION':
                            self.assertEqual(row['rule'], 'Ac_cdc05')
                            self.assertIn('top.q', row['rationale'])
                        elif tap == f'm[{bits[2]}]':
                            self.assertEqual(row['sync_stages'], 3)

    def test_vector_that_shifts_whole_words(self):
        """A flat vector that moves on by a word has a stage in each word, as an array or registers have."""
        two, three, bad = ("CAUTION", "Ac_cdc04", 2), ("CAUTION", "Ac_cdc04", 3), ("VIOLATION", "Ac_cdc01", None)
        for store, write, read, expected in (
            ("[7:0]", "s <= {s[3:0], a};", "s[7:4]", two),
            ("[7:0]", "s <= {s, a};", "s[7 -: 4]", two),
            ("[7:0]", "s <= s << 4 | a;", "s[4 +: 4]", ("CAUTION", "Ac_cdc02", 2)),
            ("[7:0]", "s <= {a, s[7:4]};", "s[3:0]", two),
            ("[0:7]", "s <= {s[4:7], a};", "s[0:3]", two),
            ("[8:1]", "s <= {s[4:1], a};", "s[8:5]", two),
            ("[7:0]", "for (int i = 0; i < 8; i++) s[i] <= i < 4 ? a[i] : s[i-4];", "s[7:4]", two),
            ("[7:0]", "if (!rst_n) s <= 0; else s <= {s[3:0], a};", "s[7:4]", two),
            ("[7:0]", "if (sel) s <= {s[3:0], a};", "s[7:4]", two),
            ("[11:0]", "s <= {s[7:0], a};", "s[11:8]", three),
            ("[11:0]", "s <= {s[7:0], a};", "s[7:4]", two),
            # Something takes a bit of the first word.
            ("[7:0]", "s <= {s[3:0], a};", "s", bad),
            ("[7:0]", "s <= {s[3:0], a};", "s[4:1]", bad),
            ("[7:0]", "s <= {a, s[7:4]};", "s[4:1]", bad),
            ("[8:1]", "s <= {s[4:1], a};", "s[8:5] ^ s[4]", bad),
            ("[7:0]", "s <= {s[3:0], a};", "s[7:4] ^ s[3]", bad),
            ("[7:0]", "s <= {s[3:0], a};", "s[{sel, 2'b00} +: 4]", bad),
            ("[7:0]", "if (s[0]) s <= {s[3:0], a};", "s[7:4]", bad),
            ("[7:0]", "s <= {s[3:0], a}; r3 <= s[2];", "{s[7:5], r3}", ("VIOLATION", "Ac_cdc05", 2)),
            # The words do not move on as they are.
            ("[7:0]", "s <= {s[3:0] + 4'd1, a};", "s[7:4]", bad),
            ("[7:0]", "s <= {s[3:0] ^ s[7:4], a};", "s[7:4]", bad),
            ("[7:0]", "s <= {s[0], s[3:1], a};", "s[7:4]", bad),
            ("[6:0]", "s <= {s[2:0], a};", "s[6:4]", bad),
        ):
            with self.subTest(store=store, write=write, read=read):
                row, = self.run_cdc(f"""
logic [3:0] a, w;
logic {store} s;
logic r3;
always_ff @(posedge clk_a) a <= {{d, e, sel, d & e}};
always_ff @(posedge clk_b) begin {write} end
assign w = {read};
assign {{q, r}} = w[1:0];
""", extended=False)
                self.assertEqual((row["category"], row["rule"], row.get("sync_stages")), expected)

    def test_next_value_with_a_name_of_its_own(self):
        """`p_d` and `p` are one synchronizer, as long as nothing else takes what its first stage holds."""
        two, three, words = ("INFO", "Ac_cdc01", 2), ("INFO", "Ac_cdc01", 3), ("CAUTION", "Ac_cdc04", 2)
        mux, bad, early = ("CAUTION", "Ac_cdc02", 2), ("VIOLATION", "Ac_cdc01", None), ("VIOLATION", "Ac_cdc05", 2)
        pair, shift = "logic [1:0]", "assign p_d = {p[0], a};"
        reader = "module top_reader(output logic y); assign y = top.p_d[1]; endmodule\n"
        for store, value, read, expected in (
            (pair, shift, "assign q = p[1];", two),
            (pair, "always_comb p_d = {a, p[1]};", "assign q = p[0];", two),
            (pair, "always_comb begin p_d = p; if (sel) p_d = {p[0], a}; end", "assign q = p[1];", mux),
            ("logic [2:0]", "assign p_d = {p[1:0], a};", "assign q = p[2];", three),
            ("logic [2:0]", "assign p_d = {p[1:0], a};", "assign q = p[2] ^ p[1];", two),
            (pair, "always_comb for (int i = 0; i < 2; i++) p_d[i] = i == 0 ? a : p[i-1];", "assign q = p[1];", mux),
            ("struct packed {logic last, first;}", "assign p_d = '{last: p.first, first: a};", "assign q = p.last;", two),
            ("logic [7:0]", "assign p_d = {p[3:0], w};", "assign q = ^p[7:4];", words),
            ("logic [1:0][3:0]", "assign p_d = {p[0], w};", "assign q = ^p[1];", words),
            # Something takes the first stage.
            (pair, shift, "assign q = p[0];", bad),
            (pair, shift, "assign q = p[1]; assign r = p_d[1];", bad),
            (pair, shift, "assign q = p[1]; always_ff @(posedge clk_b) r <= p_d[1];", early),
            (pair, shift, "assign q = p[1]; always_ff @(posedge clk_b) if (p_d[1]) r <= d;", bad),
            (pair, shift, "assign q = p[1]; always_ff @(posedge p_d[1]) r <= d;", bad),
            (pair, shift, "assign q = p[1]; top_reader u(r);", bad),
            (pair, "always_comb begin p_d = p; if (p[0]) p_d = {p[0], a}; end", "assign q = p[1];", bad),
            ("logic [7:0]", "assign p_d = {p[3:0], w};", "assign q = ^p_d[7:4];", bad),
            # The stages do not move on as they are.
            (pair, "assign p_d = {p[0] & sel, a};", "assign q = p[1];", bad),
            (pair, "assign p_d = {a, a};", "assign q = p[1];", bad),
            ("logic [2:0]", "assign p_d = {p[0], p[0], a};", "assign q = p[2] ^ p[1];", bad),
        ):
            with self.subTest(store=store, value=value, read=read):
                row, = self.run_cdc(f"""
logic a;
logic [3:0] w;
{store} p, p_d;
always_ff @(posedge clk_a) begin a <= d; w <= {{d, e, sel, d & e}}; end
{value}
always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) p <= '0; else p <= p_d;
{read}
""", extended=False, extra=reader)
                self.assertEqual((row["category"], row["rule"], row.get("sync_stages")), expected)

    def test_shift_register_behind_the_first_flop(self):
        """FPGA libraries write a synchronizer as one flop and a shift register of the other stages."""
        two, three, four = (("INFO", "Ac_cdc01", stages) for stages in (2, 3, 4))
        bad, early = ("VIOLATION", "Ac_cdc01", None), ("VIOLATION", "Ac_cdc05", 3)
        for store, write, read, expected in (
            ("[1:0] s", "s <= {s[0], m};", "s[1]", three),
            ("[2:0] s", "s <= {s[1:0], m};", "s[2]", four),
            ("[1:0] s", "s <= {m, s[1]};", "s[0]", three),
            ("[1:0] s", "if (!rst_n) s <= 0; else s <= {s[0], m};", "s[1]", three),
            ("s [2]", "s[0] <= m; s[1] <= s[0];", "s[1]", three),
            ("s [2]", "s[0] <= m; for (int i = 1; i < 2; i++) s[i] <= s[i-1];", "s[1]", three),
            ("s [2]", "for (int i = 0; i < 2; i++) s[i] <= i == 0 ? m : s[i-1];", "s[1]", three),
            ("[1:0] s, s_d; assign s_d = {s[0], m}", "s <= s_d;", "s[1]", three),
            # Its first element is the second stage, which anything can read.
            ("[1:0] s", "s <= {s[0], m};", "s[0] & ~s[1]", two),
            ("s [2]", "s[0] <= m; s[1] <= s[0];", "s[0] & ~s[1]", two),
            ("[1:0] s", "s <= {s[0] ^ s[1], m};", "s[1]", two),
            # Something else takes the first flop, or the shift register takes something else.
            ("[1:0] s", "s <= {s[0], m};", "s[1] & m", early),
            ("s [2]", "for (int i = 0; i < 2; i++) s[i] <= i == 0 ? m : s[i-1];", "s[1] & m", early),
            ("[3:0] s", "s <= {s[1:0], m, m};", "s[3] ^ s[2]", early),
            ("[1:0] s", "s <= {s[0], m & sel};", "s[1]", bad),
            ("[1:0] s", "if (sel) s <= {s[0], m}; else s <= {s[0], sel};", "s[1]", bad),
        ):
            with self.subTest(store=store, write=write, read=read):
                row, = self.run_cdc(f"""
logic a, m;
logic {store};
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) m <= a;
always_ff @(posedge clk_b) begin {write} end
assign q = {read};
""", extended=False)
                self.assertEqual((row["category"], row["rule"], row.get("sync_stages")), expected)

    def test_second_stage_that_is_a_word_of_first_flops(self):
        """Each bit of `s <= {n, m}` copies a flop of its own, as if a wire held the word."""
        fine, early = ("INFO", "Ac_cdc01", 2), ("VIOLATION", "Ac_cdc05", 2)
        bad, meet = ("VIOLATION", "Ac_cdc01", None), ("CAUTION", "Ac_cdc03", 2)
        for store, write, sink, *expected in (
            ("[1:0] s", "s <= {n, m};", "s", fine, fine),
            ("[1:0] s", "if (!rst_n) s <= 0; else s <= {n, m};", "s", fine, fine),
            ("[1:0] s", "s[0] <= m; s[1] <= n;", "s", fine, fine),
            ("s [2]", "s[0] <= m; s[1] <= n;", "{s[1], s[0]}", fine, fine),
            ("[2:0] s", "s <= {s[0], n, m};", "s[2:1]", fine, fine),
            # The two signals meet in the next logic, in the register itself, or in its enable.
            ("[1:0] s", "s <= {n, m};", "&s", meet, meet),
            ("[2:0] s", "s <= {s[1] & s[0], n, m};", "s[2]", meet, meet),
            ("[1:0] s", "if (!s[0]) s <= {n, m};", "s[1]", meet, meet),
            # Something else takes a first flop, or a bit takes more than one of them.
            ("[1:0] s", "s <= {n, m};", "{s[1], m}", early, fine),
            ("[2:0] s", "s <= {n, m, m};", "{s[2], s[1] ^ s[0]}", early, fine),
            ("[1:0] s", "s <= {n, m ^ n};", "s", bad, bad),
            ("[1:0] s", "s <= sel ? {n, m} : {m, n};", "s", bad, bad),
            ("[1:0] s", "if (sel) s <= {n, m}; else s <= {m, n};", "s", bad, bad),
        ):
            with self.subTest(store=store, write=write, sink=sink):
                rows = self.run_cdc(f"""
logic a, b, m, n;
logic {store};
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin m <= a; n <= b; {write} end
assign {{q, r}} = {sink};
""", extended=False)
                self.assertEqual([(c["category"], c["rule"], c.get("sync_stages")) for c in rows], expected)

    def test_flops_that_each_take_a_part_of_one_value(self):
        """`{n, m} <= f;` is `n <= f[1]; m <= f[0];`."""
        fine, early = ("INFO", "Ac_cdc01", 2), ("VIOLATION", "Ac_cdc05", 2)
        bad, meet = ("VIOLATION", "Ac_cdc01", None), ("CAUTION", "Ac_cdc03", 2)
        for body, sink, *expected in (
            ("{n, m} <= f;", "{n, m}", fine, fine),
            ("if (!rst_n) {n, m} <= 0; else {n, m} <= f;", "{n, m}", fine, fine),
            ("{s[0], s[1]} <= f;", "s", fine, fine),
            ("{s, n} <= {1'b0, f};", "{s[0], n}", fine, fine),
            ("{n, m} <= {f[0], f};", "{n, m}", fine, fine), # one bit too wide
            ("logic x, y; {x, y} = f; n <= x; m <= y;", "{n, m}", fine, fine),
            ("{s[0], {n, m}} <= {sel, f};", "{n, m}", fine, fine),
            ("{n, m, f} <= {f, b, a};", "{n, m}", fine, fine),
            ("{{n, m}, f[1], f[0]} <= {f, {b, a}};", "{n, m}", fine, fine),
            # The two signals meet behind the flops.
            ("{n, m} <= f;", "n & m", meet, meet),
            ("{n, m, f} <= {f, b, a};", "n & m", meet, meet),
            ("{n, m} <= f; s <= {n, n | m};", "s", meet, meet),
            # Something else takes a bit of the first stage, or a flop takes both.
            ("{n, m} <= f; s[0] <= f[0];", "{n, m}", early, fine),
            ("{s[0], n, m} <= {f[0], f};", "{n, m}", early, fine),
            ("{n, m, f} <= {f[0], f[0], b, a};", "{n, m}", early, ("VIOLATION", "Ac_cdc01", None)),
            ("{n, m} <= f ^ {f[0], f[1]};", "{n, m}", bad, bad),
            ("{n, m} <= sel ? f : {f[0], f[1]};", "{n, m}", bad, bad),
        ):
            with self.subTest(body=body, sink=sink):
                first = "" if "b, a" in body else "f <= {b, a};"
                rows = self.run_cdc(f"""
logic a, b, m, n;
logic [1:0] f, s;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin {body} {first} end
assign {{q, r}} = {sink};
""", extended=False)
                self.assertEqual([(c["category"], c["rule"], c.get("sync_stages")) for c in
                                  sorted(rows, key=lambda c: c["source"])], expected)

    def test_compound_assignment_reads_its_target(self):
        """`s <<= 1;` is `s = s << 1;`: it moves the stages, and it reads the first one."""
        fine, early = ("INFO", "Ac_cdc01", 2), ("VIOLATION", "Ac_cdc05", 2)
        for body, sink, other, expected in (
            ("s <<= 1; s[0] = a;", "s[1]", "sel", fine),
            ("s >>= 1; s[1] = a;", "s[0]", "sel", fine),
            ("if (!rst_n) s = 0; else begin s <<= 1; s[0] = a; end", "s[1]", "sel", fine),
            ("for (int i = 0; i < 1; i++) s <<= 1; s[0] = a;", "s[1]", "sel", fine),
            ("w <<= 1; w[0] = a;", "w[2]", "sel", ("INFO", "Ac_cdc01", 3)),
            ("logic [1:0] t; t = f; t >>= 1; n <= t[1]; f <= {a, 1'b0};", "n", "f[1]", fine),
            # Another flop takes the first stage as well.
            ("s <<= 1; s[0] = a;", "s[1]", "s[0]", early),
            ("s >>= 1; s[1] = a;", "s[0]", "s[1]", early),
            ("for (int i = 0; i < 1; i++) s <<= 1; s[0] = a;", "s[1]", "s[0]", early),
            ("if (sel) s <<= 1; s[0] = a;", "s[1]", "s[0]", early),
            ("w <<= 1; w[0] = a;", "w[2]", "w[0]", early),
            ("logic [1:0] t; t = f; t >>= 1; n <= t[0]; f <= {a, 1'b0};", "n", "f[1]", early),
            ("logic [1:0] t; t = f; t += 1; s <= t; f <= {a, 1'b0}; n <= f[1];", "n", "s[1]", early),
            ("f <= {a, 1'b0}; n <= v[0];", "n", "f[1]", early), # v is f >> 1
            # The block writes each bit of w before it reads them, so w is no flop.
            ("w[2:1] = 0; w[0] = a; w[0] ^= sel; {s, n} <= w; f[0] <= n;", "f[0]", "sel", ("CAUTION", "Ac_cdc02", 2)),
        ):
            with self.subTest(body=body, other=other):
                rows = self.run_cdc(f"""
logic a, n;
logic [1:0] f, s, v;
logic [2:0] w;
always_ff @(posedge clk_a) a <= d;
always_comb begin v = f; v >>= 1; end
always_ff @(posedge clk_b) begin {body} end
always_ff @(posedge clk_b) r <= {other};
assign q = {sink};
""", extended=False)
                self.assertEqual([(c["category"], c["rule"], c.get("sync_stages")) for c in rows], [expected])

    def test_signals_that_share_a_register_and_do_not_meet(self):
        """A bit reaches the others only if a condition or the data of the register itself reads it."""
        for write, use, rule in (
            ("s <= {n, m};", "always_ff @(posedge clk_b or negedge s[0]) if (!s[0]) q <= 0; else q <= d;", "Ac_cdc01"),
            ("s <= {n, m};", "always_ff @(posedge s[0]) q <= d;", "Ac_cdc01"),
            ("s[1] <= n; if (!s[0]) s[0] <= m;", "assign q = s[0];", "Ac_cdc01"),
            ("s[1] <= n; s[0] <= m ^ s[0];", "assign q = s[0];", "Ac_cdc01"),
            ("s[0] <= m; if (!s[0]) s[1] <= n;", "assign q = s[0];", "Ac_cdc03"),
            ("s[0] <= m; s[1] <= n ^ s[0];", "assign q = s[0];", "Ac_cdc03"),
        ):
            with self.subTest(write=write, use=use):
                rows = self.run_cdc(f"""
logic a, b, m, n;
logic [1:0] f, s;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin f <= {{b, a}}; m <= f[0]; n <= f[1]; {write} end
{use}
assign r = s[1];
""", extended=False)
                self.assertEqual([(c["rule"], c["sync_stages"]) for c in rows], [(rule, 2)] * 2)

    def test_signals_that_meet_behind_shift_registers(self):
        """The later stages of a synchronizer and a delay line after it are followed as flops are."""
        for store, write, one, two in (
            ("m, n, [1:0] s, t", "m <= a; s <= {s[0], m}; n <= b; t <= {t[0], n};", "s[1]", "t[1]"),
            ("m, n, [1:0] s, t", "m <= a; s <= {s[0], m}; n <= b; t <= {t[0], n};", "s[0]", "t[1]"),
            ("[1:0] s, t", "if (sel) begin s <= {s[0], a}; t <= {t[0], b}; end", "s[1]", "t[1]"),
            ("[2:0] s, t", "s <= {s[1:0], a}; t <= {t[1:0], b};", "s[1] & ~s[2]", "t[1] & ~t[2]"),
            ("[1:0] s, t", "if (sel) begin s <<= 1; s[0] = a; t = t << 1; t[0] = b; end", "s[1]", "t[1]"),
            ("[2:0] s, t", "s >>= 1; s[2] = a; t = t >>> 1; t[2] = b;", "s[1] & ~s[0]", "t[1] & ~t[0]"),
            ("[1:0] s, t, u, v", "s <= {s[0], a}; u <= {u[0], s[1]}; t <= {t[0], b}; v <= {v[0], t[1]};",
             "u[1]", "v[1]"),
        ):
            for sink, expected in ((f"q = {one} & {two}", ("CAUTION", "Ac_cdc03")),
                                   (f"{{q, r}} = {{{one}, {two}}}", ("INFO", "Ac_cdc01"))):
                with self.subTest(store=store, write=write, sink=sink):
                    flops = "".join(f"logic {name};\n" for name in store.replace(", [", ";[").split(";"))
                    rows = self.run_cdc(f"""
logic a, b;
{flops}
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin {write} end
assign {sink};
""", extended=False)
                    self.assertEqual([(c["category"], c["rule"]) for c in rows], [expected] * 2)
                    self.assertNotIn("Incomplete", rows[0]["rationale"] + rows[1]["rationale"])

    def test_second_stage_inside_a_word_must_only_copy(self):
        for store, safe in (
            ("wire [2:0] n = {a[1], v[0], a[0]}; always_ff @(posedge clk_b) v <= n;", True),
            ("wire [2:0] n = {a[1], k ? v[0] : d, a[0]}; always_ff @(posedge clk_b) v <= n;", False),
            ("wire [2:0] n = {a[1], sel ? v[0] : k, a[0]}; always_ff @(posedge clk_b) v <= n;", False),
            ("always_ff @(posedge clk_b) begin v[2] <= a[1]; v[0] <= a[0]; if(k) v[1] <= v[0]; else v[1] <= d; end", False),
            ("always_ff @(posedge clk_b) begin logic t; t = v[0]; if(k) t = d; v <= {a[1], t, a[0]}; end", False),
        ):
            with self.subTest(store=store):
                row, = self.run_cdc(f"""
logic [1:0] a;
logic [2:0] v;
logic k;
always_ff @(posedge clk_a) a <= {{e, d}};
always_ff @(posedge clk_b) begin k <= !k; q <= v[2]; end
assign r = v[1];
{store}
""", extended=False)
                self.assertEqual(row["category"], "CAUTION" if safe else "VIOLATION")

    def test_third_stage_must_take_the_synchronized_bit(self):
        for expr, stages in (("s", 3), ("s >> 1", 2), ("{s[1], s[1]}", 2), ("{s[0], s[0]}", 2)):
            with self.subTest(expr=expr):
                row, = self.run_cdc(f"""
logic a, w;
logic [1:0] s, y;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin
    logic [1:0] t;
    w <= a;
    s <= {{1'b0, w}};
    t = {expr};
    y <= t;
end
assign {{q, r}} = y;
""", "--sync-stages", "3", extended=False)
                self.assertEqual((row["category"], row["sync_stages"]), ("INFO" if stages == 3 else "VIOLATION", stages))

    def test_each_lane_of_a_first_stage_has_its_chain(self):
        """--sync-stages needs the shortest chain behind a wide first stage, wherever it is written."""
        two, three, shift = "p <= m[1];", "n <= m[0]; q <= n;", "s <= {s[0], m[0]};"
        for chains, stages in ((three + two, 2), (two + three, 2), (shift + two, 2), (two + shift, 2),
                               (three + two + "r <= p;", 3), (shift + two + "r <= p;", 3)):
            with self.subTest(chains=chains):
                row, = self.run_cdc(f"""
logic n, p;
logic [1:0] a, m, s;
always_ff @(posedge clk_a) a <= {{e, d}};
always_ff @(posedge clk_b) begin m <= a; {chains} end
""", "--sync-stages", "3", extended=False)
                self.assertEqual((row["category"], row["rule"], row["sync_stages"]),
                                 ("CAUTION" if stages == 3 else "VIOLATION", "Ac_cdc04", stages))

    def test_loop_synchronizers_that_meet_again(self):
        for stages in ("[2:0] {0}", "{0} [3]", "{0} [2:0]"):
            for sink, row in (("m[2] & n[2]", ("Ac_cdc03", 3)), ("m[2]", ("Ac_cdc01", 4))):
                with self.subTest(stages=stages, sink=sink):
                    rows = self.run_cdc(f"""
logic s, t;
logic {stages.format("m")};
logic {stages.format("n")};
always_ff @(posedge clk_a) begin s <= d; t <= e; end
always_ff @(posedge clk_b) begin
    for (int i = 0; i < 3; i++) begin m[i] <= i == 0 ? s : m[i-1]; n[i] <= i == 0 ? t : n[i-1]; end
    q <= {sink};
    r <= n[2];
end
""")
                    self.assertEqual([(c["rule"], c["sync_stages"]) for c in rows], [row] * 2)
        # An enabled shift is followed from bit to bit, which a loop does not tell.
        rows = self.run_cdc("""
logic s, t;
logic [2:0] m, n;
always_ff @(posedge clk_a) begin s <= d; t <= e; end
always_ff @(posedge clk_b) if (sel) begin
    for (int i = 1; i < 3; i++) begin m[i] <= m[i-1]; n[i] <= n[i-1]; end
    m[0] <= s; n[0] <= t;
end
assign q = m[2] & n[2];
""")
        self.assertEqual(["Incomplete reconvergence analysis" in c["rationale"] for c in rows], [True] * 2)

    def test_blocking_writes_act_within_the_block(self):
        """A statement that runs later reads the new value. One that runs earlier reads the flop."""
        stage, direct = [("t", "INFO", "two_ff")], [("q", "VIOLATION", "none")]
        for block, expected in (
            ("q <= t; t = a;", stage),
            ("{q, t} = {t, a};", stage),
            ("{t, q} = {a, t};", stage),
            ("{t, q} = {a, t & e};", [("t", "VIOLATION", "none")]),
            ("if (e) t = 0; {t, q} = {a, t & e};", [("t", "VIOLATION", "none")]),
            ("{t, u} = {a, t}; q <= u;", stage),
            ("t = a; q <= t;", direct),
            ("if (!rst_n) begin t = 0; q <= 0; end else begin q <= t; t = a; end", stage),
            ("case (e) 1'b0: t = 0; default: begin q <= t; t = a; end endcase", stage),
            ("if (e) t = a; q <= t;", direct + [("t", "VIOLATION", "none")]),
            # A condition is read before its branch runs.
            ("if (t) begin t = 0; q <= ~q; end t = a;", [("t", "VIOLATION", "none")]),
            ("t = a; if (t) begin t = 0; q <= ~q; end", direct),
            ("n = 0; n[e] = a; q <= n[sel];", direct),
            ("automatic logic x = a; q <= x;", direct),
            ("automatic logic x = t; t = a; q <= x;", stage),
            ("q <= t; get(a, t);", stage),
            ("get(a, t); q <= t;", direct),
            ("pass(t, q); t = a;", stage),
            ("t = 0; if (a) t++; q <= t;", direct),
            ("if (a) --q;", direct),
            ("t = 0; repeat (2) t = t ^ a; q <= t;", direct),
            ("t = a; for (int i = 0; i < 2; i++) begin q <= u; u = t; end", direct + [("u", "VIOLATION", "none")]),
            # The only pass of a loop finds what the last clock edge left.
            ("for (int i = 0; i < 1; i++) begin q <= t; t = a; end", stage),
            ("for (i = 3; i > 2; i--) begin q <= t; t = a; end", stage),
            ("foreach (one[i]) begin q <= t; t = a; end", stage),
            ("for (int i = 0; i < 1; i++) begin q <= t; t = a; if (e) i--; end", direct + [("t", "VIOLATION", "none")]),
            ("for (int i = 0; i < 2; i++) for (int j = 0; j < 1; j++) begin q <= t; t = a; end",
             direct + [("t", "VIOLATION", "none")]),
            # A branch that sets all of a variable before it reads it needs no flop for it.
            ("if (!rst_n) q <= 0; else begin if (e) t = a; else t = ~a; q <= t; end", direct),
            ("if (!rst_n) q <= 0; else begin if (e) t = a; q <= t; end", direct + [("t", "VIOLATION", "none")]),
            ("if (sel) begin if (e) t = a; else t = 0; q <= t; end else q <= 0;", direct),
            ("if (sel) begin if (e) t = a; else t = 0; q <= t; end else q <= t;", direct + [("t", "VIOLATION", "none")]),
            ("if (e) begin n[1:0] = w[1:0]; n[3:2] = w[3:2]; m <= n; end", [("m", "VIOLATION", "none")]),
            ("case (e) 0: t = a; 1: t = ~a; endcase q <= t;", direct),
            ("case ({e, sel}) 0: t = a; 1: t = ~a; 3: t = 0; 2: t = 1; endcase q <= t;", direct),
            ("case ({e, sel}) 0: t = a; 1: t = ~a; 3: t = 0; 4: t = 1; endcase q <= t;",
             direct + [("t", "VIOLATION", "none")]),
            ("case (mode) A: t = a; B, C: t = ~a; D: t = 0; endcase q <= t;", direct),
            ("case (mode) A: t = a; B, C: t = ~a; endcase q <= t;", direct + [("t", "VIOLATION", "none")]),
            ("casez ({e, sel}) 2'b1?: t = a; 2'b01: t = ~a; 2'b00: t = 0; endcase q <= t;", direct),
            ("casez ({e, sel}) 2'b1?: t = a; 2'b01: t = ~a; endcase q <= t;", direct + [("t", "VIOLATION", "none")]),
            ("unique case (1'b1) e: t = a; sel: t = ~a; endcase q <= t;", direct),
            ("unique0 case (1'b1) e: t = a; sel: t = ~a; endcase q <= t;", direct + [("t", "VIOLATION", "none")]),
            ("unique case (1'b1) e: t = a; sel: t = ~a; default: ; endcase q <= t;",
             direct + [("t", "VIOLATION", "none")]),
            # What limits a loop or leaves a block decides what the block writes.
            ("for (int i = 0; i < (a ? 2 : 1); i++) q <= ~q;", direct),
            ("t = 0; for (int i = 0; i < 2; i++) begin if (a) break; t = ~t; end q <= t;", direct),
            ("t = 0; for (int i = 0; i < 2; i++) begin if (a) continue; t = ~t; end q <= t;", direct),
            ("for (int i = 0; i < 2; i++) begin if (a) break; for (int j = 0; j < 2; j++) q <= ~q; end", direct),
            ("for (int i = 0; i < 2; i++) begin if (a) continue; for (int j = 0; j < 2; j++) q <= ~q; end", direct),
            (("for (int i = 0; i < 3; i++) case (i) 1: begin break; continue; end "
              "default: for (int j = 0; j < 2; j++) q <= a; endcase"), direct),
            # A jump that an earlier one can skip passes on what decides the earlier one.
            ("t = 0; for (int i = 0; i < 2; i++) begin t = ~t; if (a) continue; if (e) break; end q <= t;", direct),
            ("t = 0; for (int i = 0; i < 2; i++) begin t = ~t; if (a) continue; break; end q <= t;", direct),
            (("t = 0; begin : part for (int i = 0; i < 2; i++) begin if (a) continue; if (e) disable part; end "
              "t = 1; end q <= t;"), direct),
            (("begin : part for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) begin if (a) break; "
              "if (e) disable part; end q <= ~q; end"), direct),
            ("begin : part if (a) disable part; q <= ~q; end", direct),
            # What follows a jump without a condition may never happen, so it replaces no earlier write.
            ("q <= a; begin : part disable part; q <= 0; end", direct),
            ("q <= a; for (int i = 0; i < 1; i++) begin break; q <= 0; end", direct),
            ("begin : part begin : inner for (int i = 0; i < 2; i++) disable inner; disable part; end q <= a; end", direct),
            ("begin begin : part q <= ~q; end disable part; q <= a; end", direct),
            ("q <= a; begin : part begin : inner if (e) disable inner; disable part; end q <= 0; end", direct),
            # In the other branch, or before the jump in the only pass, nothing depends on it.
            ("for (int i = 0; i < 2; i++) if (e) begin if (a) continue; end else for (int j = 0; j < 2; j++) q <= ~q;", []),
            ("for (int i = 0; i < 2; i++) case (e) 0: if (a) continue; default: q <= ~q; endcase", []),
            ("for (int i = 0; i < 2; i++) if (i == 0) begin if (a) break; end else q <= ~q;", direct),
            ("for (int i = 0; i < 2; i++) if (i == 0) begin if (a) continue; end else q <= ~q;", []),
            ("for (int i = 0; i < 1; i++) begin q <= ~q; if (a) break; end", []),
            ("for (int i = 0; i < 1; i++) begin if (a) break; q <= ~q; end", direct),
            # `disable` of a block goes on after the block, as `continue` does if it is the loop body.
            ("begin begin : part if (a) disable part; end q <= ~q; end", []),
            ("for (int i = 0; i < 2; i++) begin : part q <= ~q; if (a) disable part; end", []),
            ("for (int i = 0; i < 2; i++) begin : part if (a) disable part; q <= ~q; end", direct),
            (("t = 0; for (int i = 0; i < 2; i++) begin : part t = ~t; if (a) disable part; if (e) break; end "
              "q <= t;"), direct),
            (("t = 0; for (int i = 0; i < 2; i++) begin t = ~t; begin : part if (a) disable part; "
              "if (e) break; end end q <= t;"), direct),
            (("begin : part for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) if (j == 0) begin "
              "if (a) disable part; end else q <= ~q; end"), direct),
            ("forever begin q <= a; break; end", direct),
            # What ends a loop early decides the value of its counter, up to the next one that sets it.
            ("begin : part for (i = 0; i < 4; i = i + 1) if (a) disable part; end q <= i[2];", direct),
            ("begin : part for (i = 0; i < 4; i = i + 1) if (a) disable part; end if (i == 4) q <= ~q;", direct),
            ("for (i = 0; i < 4; i++) if (a) break; q <= i[2];", direct),
            ("for (i = 0; i < 4 && !a; i++); if (i == 4) q <= ~q;", direct),
            ("for (i = 0; i < 4; i++) begin if (a) continue; if (e) break; end q <= i[2];", direct),
            ("for (i = 0; i < 4; i++) if (a) break; if (e) i = 2; q <= i[2];", direct),
            ("begin : part for (i = 0; i < 4; i++) if (a) disable part; end t = i[2]; q <= t;", direct),
            ("begin : part for (i = 0; i < 4; i++) if (a) disable part; end t = i == 4; if (t) q <= ~q;", direct),
            ("i = 0; if (e) i = 1; if (i == 0) begin for (i = 0; i < 4; i++) if (a) break; q <= ~q; end", []),
            ("for (i = 0; i < 4; i++) if (a) break; if (i < 4) for (i = 0; i < 2; i++) q <= ~q;", direct),
            ("for (i = 0; i < 4; i++) if (a) break; i = 0; if (i == 0) begin i = 1; q <= ~q; end", []),
            (("for (int j = 0; j < 2; j++) begin for (i = 0; i < 4; i++) if (a) break; "
              "if (i < 4) begin q <= ~q; break; end end"), direct),
            ("for (i = 0; i < 4; i++) if (a) continue; q <= i[2];", []),
            ("for (i = 0; i < 4; i++) if (a) break; i = 2; q <= i[2];", []),
            ("for (i = 0; i < 4; i++) if (a) break; for (i = 0; i < 4; i++) m[i] <= ~m[i];", []),
            ("begin : part for (i = 0; i < 4; i++) if (a) disable part; end for (i = 0; i < 2; i++) q <= ~q;", []),
            # Each pass has its own lane.
            ("for (int i = 0; i < 4; i++) begin m[i] <= n[i]; n[i] = w[i]; end", [("n", "CAUTION", "two_ff")]),
            ("for (int i = 0; i < 4; i++) begin n[i] = w[i]; m[i] <= n[i]; end", [("m", "VIOLATION", "none")]),
        ):
            for extended in (False, True):
                with self.subTest(block=block, extended=extended):
                    rows = self.run_cdc(f"""
logic a, t, u;
logic one [1];
int i;
enum logic [1:0] {{A, B, C, D}} mode;
logic [3:0] w, n, m;
task automatic get(input logic i, output logic o); o = i; endtask
task automatic pass(inout logic v, output logic o); o = v; v = 0; endtask
always_ff @(posedge clk_a) begin a <= d; w <= {{w[2:0], d}}; end
always @(posedge clk_b) begin {block} end
assign r = ^m;
""", extended=extended)
                    self.assertEqual([(c["dest"].removeprefix("top."), c["category"], c["sync_type"]) for c in rows
                                      if not c["recommendation"].startswith("No bit of")], expected)

    def test_clock_behind_a_variable_of_the_block(self):
        """A register samples the clock that its block first stores in a variable."""
        for block, extended in itertools.product((
            "t = clk_a; q <= t;", "t = clk_a; u = t & e; q <= u;", "automatic logic v; v = clk_a; q <= v;",
        ), (False, True)):
            with self.subTest(block=block, extended=extended):
                row, = self.run_cdc(f"logic t, u; always_ff @(posedge clk_b) begin {block} end", extended=extended)
                self.assertEqual((row["source"], row["dest"], row["category"], row["rule"]),
                                 ("top.clk_a", "top.q", "CAUTION", "Ac_cdc09"))

    def test_stages_read_where_they_are_written(self):
        """The block that shifts can also use a stage: in the same assignment, or after a blocking one."""
        for block, stages in (
            ("{q, s} <= {s[0] & e, s[0], a};", 0),
            ("{q, s} <= {s[1] & e, s[0], a};", 2),
            ("{q, s} <= {s, a};", 3),
            ("{q, m[1]} <= {m[0] & e, m[0]}; m[0] <= a;", 0),
            ("s = {s[0], a}; q <= s[1] & e;", 0),
            ("q <= s[1] & e; s = {s[0], a};", 2),
            # One register that takes the new value of the last stage is that stage. Two are not.
            ("s = {s[0], a}; q <= s[1];", 2),
            ("s = {s[0], a}; q <= s[1]; r <= s[1];", 0),
            ("s = {s[0], a}; x = s[1]; q <= x;", 2),
            ("s = {s[0], a}; x = s[1]; q <= x; r <= x;", 0),
            ("t = {t[1:0], a}; q <= t[2] & e;", 2),
            ("s = {s[0], a}; if (s[1]) q <= ~q;", 0),
            ("s = {s[0], a}; x = s[1]; q <= x & e;", 0),
            ("m[1] = m[0]; m[0] = a; q <= m[1] & e;", 0),
            ("q <= m[1] & e; m[1] = m[0]; m[0] = a;", 2),
            ("for (int i = 2; i > 0; i--) n[i] = n[i-1]; n[0] = a; q <= n[2] & e;", 2),
        ):
            for extended in (False, True):
                with self.subTest(block=block, extended=extended):
                    rows = self.run_cdc(f"""
logic a, x;
logic [1:0] s;
logic [2:0] t;
logic m [2], n [3];
always_ff @(posedge clk_a) a <= d;
always @(posedge clk_b) begin {block} end
""", extended=extended)
                    row, = (c for c in rows if not c["recommendation"].startswith("No bit of"))
                    self.assertEqual(row["category"], "INFO" if stages else "VIOLATION")
                    if stages:
                        self.assertEqual(row["sync_stages"], stages)

    def test_stages_read_through_ports_and_paths(self):
        """A port expression or a path from outside reads the stages that it names, and no others."""
        for store, shift in (("logic [2:0] s", "s <= {s[1:0], a}"),
                             ("logic s [3]", "for (int i = 0; i < 3; i++) s[i] <= i == 0 ? a : s[i-1]")):
            for (port, sink, stages), source, header in itertools.product((
                ("s[2]", "w", 3), ("s[1]", "w", 2), ("{s[2], s[1]}", "w", 2), ("s[0]", "w", 0),
                ("{s[1], s[0]}", "w", 0), ("s[2]", "u.s[2]", 3), ("s[2]", "u.s[1]", 2), ("s[2]", "u.s[{e, sel}]", 0),
            ), ("a", "b[0]"), (
                "(input logic clk_b, a, output logic y, output .w(PORT)); STORE;",
                "(clk_b, a, y, .w(PORT)); input logic clk_b, a; output logic y; output STORE;",
            )):
                with self.subTest(store=store, port=port, sink=sink, source=source, header=header):
                    row, = self.run_cdc(f"""
logic a, b [2];
logic [1:0] w;
always_ff @(posedge clk_a) {source} <= d;
chain u (.clk_b, .a({source}), .y(r), .w(w));
assign q = ^{sink};
""", extra=f"""
module chain {header.replace("PORT", port).replace("STORE", store)}
  always_ff @(posedge clk_b) {shift};
  assign y = s[2];
endmodule
""")
                    self.assertEqual(row["category"], "INFO" if stages else "VIOLATION")
                    if stages:
                        self.assertEqual(row["sync_stages"], stages)
        # Behind a capture flop, too, an early stage on a port ends the count.
        row, = self.run_cdc("""
logic a, m;
logic [2:0] s;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) m <= a;
line u (clk_b, m, s);
assign {q, r} = {s[2], s[0]};
""", extra="""
module line(input logic clk, d, output logic [2:0] s); always_ff @(posedge clk) s <= {s[1:0], d}; endmodule
""")
        self.assertEqual((row["dest"], row["sync_stages"]), ("top.m", 2))

    def test_logic_inside_other_expressions(self):
        """Logic counts wherever an expression hides it. What only passes a value on is none."""
        for value, logic in (
            ("P ? {3{v == 3'b110}} : 3'b0", True),
            ("P ? 3'(v == 3'b110) : 3'b0", True),
            ("!P ? 3'b0 : P ? v + 1'b1 : 3'b0", True),
            ("3'(v + 1)", True),
            ("$unsigned(v ^ 3'b1)", True),
            ("$countones(v)", True),
            ("{v[2], v[2] ^ v[1], v[0]}", True),
            ("{^v, v}[3:1]", True),
            ("'{v[2], ~v[1], v[0]}", True),
            ("parity(v)", True),
            ("pass(~v)", True),
            ("P ? v : 3'b0", False),
            ("3'(v)", False),
            ("$unsigned({v[2:1], v[0]})", False),
            ("{1'b0, v}[2:0]", False),
            ("pass(v)", False),
        ):
            for first, second in ((value.replace("v", "a"), "s"), ("a", value.replace("v", "s"))):
                with self.subTest(first=first, second=second):
                    row, = self.run_cdc(f"""
parameter bit P = 1;
function automatic logic [2:0] parity(input logic [2:0] i); return P ? {{3{{^i}}}} : i; endfunction
function automatic logic [2:0] pass(input logic [2:0] i); return P ? i : 3'b0; endfunction
logic [2:0] a, s, t;
always_ff @(posedge clk_a) a <= {{a[1:0], d}};
always_ff @(posedge clk_b) begin s <= {first}; t <= {second}; end
""", extended=False)
                    self.assertEqual((row["category"], row["rule"]),
                                     ("CAUTION", "Ac_cdc04") if not logic else
                                     ("CAUTION", "Ac_cdc02") if second == "s" else ("VIOLATION", "Ac_cdc01"))

    def test_inverter_in_any_notation(self):
        """One inverter may follow the first stage. Before it, it is logic."""
        for value in ("~v", "!v", "1'(~v)", "{~v}", "{N{~v}}", "$unsigned(~v)"):
            for first, second in ((value.replace("v", "a"), "s"), ("a", value.replace("v", "s"))):
                with self.subTest(first=first, second=second):
                    row, = self.run_cdc(f"""
parameter N = 1;
logic a, s;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin s <= {first}; q <= {second}; end
""", extended=False)
                    self.assertEqual((row["category"], row["rule"], row["sync_stages"]),
                                     ("CAUTION", "Ac_cdc02", 2) if second == "s" else ("INFO", "Ac_cdc01", 2))

    def test_inverter_after_a_register_of_a_generate_block(self):
        """Where the registers are declared and written changes nothing. More logic or a second driver does."""
        ff = "always @(posedge clk_b)"
        for body in ("logic s, t; if (1) begin : g FIRST SECOND end assign q = t;",
                     "logic s, t; for (genvar i = 0; i < 1; i++) begin : g FIRST SECOND end assign q = t;",
                     "if (1) begin : g logic s, t; FIRST SECOND assign q = t; end",
                     "logic s, t; if (1) begin : g FIRST end SECOND assign q = t;",
                     "logic s, t; FIRST if (1) begin : g SECOND end assign q = t;",
                     "logic s, t; if (1) begin : g FIRST end if (1) begin : h SECOND end assign q = t;"):
            for value, driver, clean in (("~s", "", True), ("1'(~s)", "", True), ("~s & e", "", False),
                                         ("~(~s)", "", False), ("~s", f"{ff} s <= e;", False)):
                rtl = body.replace("FIRST", f"{ff} s <= a; {driver}").replace("SECOND", f"{ff} t <= {value};")
                for extended in (False, True):
                    with self.subTest(rtl=rtl, extended=extended):
                        rows = self.run_cdc(f"logic a; always_ff @(posedge clk_a) a <= d; {rtl}", extended=extended)
                        self.assertEqual({(r["category"], r["rule"]) for r in rows
                                          if r["source"] == "top.a" and r["dest"].endswith(".s")},
                                         {("INFO" if clean else "VIOLATION", "Ac_cdc01")})

    def test_inverted_input_of_a_shift_register(self):
        for store, shift in (("logic [1:0] s", "s <= {s[0], ~a};"),
                             ("logic [1:0] s", "for (int i = 0; i < 2; i++) s[i] <= i == 0 ? ~a : s[i-1];"),
                             ("logic s [2]", "s[0] <= ~a; s[1] <= s[0];")):
            with self.subTest(store=store, shift=shift):
                row, = self.run_cdc(f"""
logic a;
{store};
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin {shift} end
assign q = s[1];
""", extended=False)
                self.assertEqual((row["category"], row["rule"], row["sync_stages"]), ("CAUTION", "Ac_cdc02", 2))

    def test_second_stage_takes_each_bit_from_one_flop(self):
        """A flop that picks one of several first stages is no second stage for any of them."""
        lanes = "for (genvar g = 0; g < 4; g++) begin : u always_ff @(posedge clk_b) s[g] <= a[g]; end"
        for store, copy, stages in (
            ("logic [3:0] s, y", "y <= s;", 2),
            ("logic [3:0] s, y", "y <= {s[0], s[3:1]};", 2),
            ("logic [3:0] s, y", "for (int i = 0; i < 4; i++) y[i] <= s[i];", 2),
            ("logic [3:0] s, y", "foreach (y[i]) y[i] <= s[i];", 2),
            ("logic [3:0] s, y", "automatic logic [3:0] t; for (int i = 0; i < 4; i++) t[i] = s[i]; y <= t;", 2),
            ("logic s [4], y [4]", "y <= s;", 2),
            ("logic [3:0] s; logic y", "y <= s[fixed];", 2),
            ("logic [3:0] s; logic y", "y <= s[pick];", 0),
            ("logic [3:0] s; logic y", "automatic logic [1:0] i = pick; y <= s[i];", 0),
            ("logic [3:0] s; logic y", "automatic logic t = s[pick]; y <= t;", 0),
            ("logic [3:0] s; logic [1:0] y", "y <= s[2*pick[0] +: 2];", 0),
            ("logic [3:0] s; logic y", "case (pick) 0: y <= s[0]; 1: y <= s[1]; 2: y <= s[2]; 3: y <= s[3]; endcase", 0),
            ("logic [3:0] s; logic y", "y <= s[0]; for (int i = 1; i < 4; i++) if (pick == i) y <= s[i];", 0),
        ):
            with self.subTest(store=store, copy=copy):
                rows = self.run_cdc(f"""
logic [3:0] a;
logic [1:0] pick, fixed;
assign fixed = 2;
{store};
always_ff @(posedge clk_a) a <= {{a[2:0], d}};
always_ff @(posedge clk_b) pick <= {{pick[0], e}};
{lanes}
always_ff @(posedge clk_b) begin {copy} end
""", extended=False)
                rows = [c for c in rows if c["source"] == "top.a"]
                self.assertEqual(len(rows), 4)
                self.assertEqual({(c["category"], c["rule"]) for c in rows},
                                 {("CAUTION", "Ac_cdc04") if stages else ("VIOLATION", "Ac_cdc01")})

    def test_word_picked_through_a_temporary(self):
        """Every word that an index can pick crosses, also when a variable holds the choice."""
        for copy in ("q <= s[pick][0];", "automatic logic [1:0] t = s[pick]; q <= t[0];", "t = s[pick]; q <= t[0];",
                     "t = s[pick]; t = {t[0], t[1]}; q <= t[1];"):
            with self.subTest(copy=copy):
                rows = self.run_cdc(f"""
logic [1:0][1:0] s;
logic [1:0] t;
logic pick;
always_ff @(posedge clk_b) pick <= e;
for (genvar g = 0; g < 2; g++) begin : u always_ff @(posedge clk_a) s[g] <= {{s[g][0], d}}; end
always_ff @(posedge clk_b) begin {copy} end
""", extended=False)
                self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows],
                                 [("top.u[0].s", "top.q", "VIOLATION"), ("top.u[1].s", "top.q", "VIOLATION")])

    def test_array_of_gates_or_instances_keeps_its_lanes(self):
        launch = ("logic [1:0] x; always_ff @(posedge clk_a) x[0] <= d; always_ff @(posedge clk_b) x[1] <= e; "
                  "logic s; always_ff @(posedge clk_b) s <= sel; wire [1:0] y; ")
        extra = """
module both(input logic i, j, output logic y); assign y = i & j; endmodule
module part(input .i(v), .j(j), output logic y); logic v, j; assign y = v & j; endmodule
"""
        for array in ("buf g[1:0](y, x);", "not g[0:1](y, x);", "and g[1:0](y, x, s);", "bufif1 g[4:3](y, x, s);",
                      "both u[1:0](x, s, y);", "part u[1:0](x, s, y);"):
            for bit, crosses in ((0, True), (1, False)):
                with self.subTest(array=array, bit=bit):
                    rows = self.run_cdc(f"{launch} {array} always_ff @(posedge clk_b) q <= y[{bit}];", extra=extra)
                    self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows if c["category"] != "INFO"],
                                     [("top.x[0]", "top.q", "VIOLATION")] * crosses)
        row, = self.run_cdc("logic [3:0] a, m, s; wire [3:0] b; always_ff @(posedge clk_a) a <= {a[2:0], d}; "
                            "buf g[3:0](b, a); always_ff @(posedge clk_b) begin m <= b; s <= m; end", extended=False)
        self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc04"))
        # slang gives the last of these gates the bits of another one. No crossing may get lost.
        for bit in range(6):
            with self.subTest(bit=bit):
                row, = self.run_cdc(f"logic [5:0] x; wire [5:0] y; always_ff @(posedge clk_a) x[{bit}] <= d; "
                                    f"buf g[1:0][2:0](y, x); always_ff @(posedge clk_b) q <= y[{bit}];")
                self.assertEqual((row["source"], row["dest"], row["category"]), (f"top.x[{bit}]", "top.q", "VIOLATION"))

    def test_register_that_is_a_part_of_a_variable(self):
        """Its bits are its own, wherever it starts in the variable and however many writes fill it."""
        ok, unsafe, early = ("INFO", "Ac_cdc01"), ("VIOLATION", "Ac_cdc01"), ("VIOLATION", "Ac_cdc05")
        launch = "logic a, b, c, s; always_ff @(posedge clk_a) begin a <= d; b <= e; end always_ff @(posedge clk_b) c <= e;"
        used = "always_ff @(posedge clk_b) q <= LOW; always_ff @(posedge clk_b) if (HIGH) r <= ~r;"
        designs = (("REG <= {b, a};", used, {"top.a": ok, "top.b": unsafe}),
                   ("begin LOW <= a; HIGH <= b; end", used, {"top.a": ok, "top.b": unsafe}),
                   ("begin HIGH <= a; LOW <= b; end", used, {"top.a": unsafe, "top.b": ok}),
                   ("REG <= {c, a};", "always_ff @(posedge clk_b) q <= LOW; "
                    "always_ff @(posedge clk_b or posedge HIGH) if (HIGH) r <= 1'b0; else r <= d;", {"top.a": ok}),
                   ("begin s <= a; REG <= {s, s}; end", "assign {q, r} = {HIGH, LOW};", {"top.a": early}))
        for declaration, reg, low, high in (("logic [1:0] m;", "m", "m[0]", "m[1]"),
                                            ("struct packed {logic x; logic [1:0] m; logic y;} h;", "h.m", "h.m[0]", "h.m[1]"),
                                            ("struct packed {logic [1:0] m; logic y;} h[1:0];", "h[1].m", "h[1].m[0]", "h[1].m[1]"),
                                            ("logic [3:0] h;", "h[2:1]", "h[1]", "h[2]"),
                                            ("logic [0:3] h;", "h[1:2]", "h[2]", "h[1]"),
                                            ("logic [3:0] h;", "{h[3], h[1]}", "h[1]", "h[3]")):
            for write, reads, expected in designs:
                for block in ("always_ff @(posedge clk_b) %s", "if (1) begin : g always_ff @(posedge clk_b) %s end"):
                    with self.subTest(reg=reg, write=write, block=block):
                        body = f"{launch} {declaration} {block % write} {reads}"
                        for name, value in (("REG", reg), ("LOW", low), ("HIGH", high)):
                            body = body.replace(name, value)
                        self.assertEqual({c["source"]: (c["category"], c["rule"]) for c in self.run_cdc(body)}, expected)
        for write in ("begin m[1:0] <= a[1:0]; m[3:2] <= a[3:2]; n <= m; end",
                      "begin m[3] <= a[3]; m[2:0] <= a[2:0]; n <= m; end"):
            with self.subTest(write=write):
                row, = self.run_cdc("logic [3:0] a, m, n; always_ff @(posedge clk_a) a <= {a[2:0], d}; "
                                    f"if (1) begin : g always_ff @(posedge clk_b) {write} end", extended=False)
                self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc04"))

    def test_logic_in_a_variable_of_the_block(self):
        """A mux in a variable is logic before the first stage, as it is on a net, but only for the bits it feeds."""
        plain, logic = ("INFO", "Ac_cdc01"), ("CAUTION", "Ac_cdc02")
        for steps, expected in (
            ("t = s ? a : b; m <= t;", {"a": logic, "b": logic}),
            ("t = choose(s, a, b); m <= t;", {"a": logic, "b": logic}),
            ("t = s ? a : 1'b0; m <= t;", {"a": logic}),
            ("v = {b, a}; t = v[s]; m <= t;", {"a": logic, "b": logic}),
            ("t = same(a); m <= t;", {"a": plain}),
            ("v = {s ? a : 1'b0, b}; m <= v[1];", {"a": logic}),
            ("v = {s ? a : 1'b0, b}; m <= v[0];", {"b": plain}),
            ("v = {a, a & b}; m <= v[1];", {"a": plain}),
            ("v = {a, a & b}; m <= v[0];", {"a": logic, "b": logic}),
            ("v = '{a, a & b}; w = {v[0], v[1]}; m <= w[0];", {"a": plain}),
            ("v = {<<{a, s}}; m <= v[1];", {"a": plain}),
            ("v = {<<{a & b, s}}; m <= v[1];", {"a": logic, "b": logic}),
        ):
            for extended in (False, True):
                with self.subTest(steps=steps, extended=extended):
                    rows = self.run_cdc(f"""
logic a, b, s, m, t;
logic [1:0] v, w;
function automatic logic choose(input logic x, y, z); return x ? y : z; endfunction
function automatic logic same(input logic x); return x; endfunction
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) s <= sel;
always_ff @(posedge clk_b) begin {steps} q <= m; end
""", extended=extended)
                    self.assertEqual({c["source"].removeprefix("top."): (c["category"], c["rule"]) for c in rows},
                                     expected)

    def test_clear_in_a_variable_of_the_block(self):
        """A branch that stores a constant clears a variable as it clears a flop, so a stage can copy the variable."""
        copy, mixed, tapped = ("INFO", "Ac_cdc01"), ("VIOLATION", "Ac_cdc01"), ("VIOLATION", "Ac_cdc05")
        for steps, expected in (
            ("t = m; if (!rst_n) t = 0; q <= t;", copy),
            ("if (!rst_n) t = 0; else t = m; q <= t;", copy),
            ("u = m; if (!rst_n) u = 0; t = u; q <= t;", copy),
            ("case (k) 1'b0: t = m; default: t = 1; endcase q <= t;", copy),
            ("if (k) begin if (j) t = m; else t = 0; end else t = 1; q <= t;", copy),
            # A path that stores nothing makes a second flop of the variable.
            ("if (k) begin if (j) t = m; end else t = 1; q <= t;", tapped),
            ("case (k) 1'b0: t = m; endcase q <= t;", tapped),
            ("t = m; if (k) t = j; q <= t;", mixed),
            ("t = m; if (k) t = j ? 1'b0 : 1'b1; q <= t;", mixed),
            ("t = m; if (m) t = 0; q <= t;", mixed),
            ("t = m; if (!rst_n) t = 0; t ^= k; q <= t;", mixed),
        ):
            with self.subTest(steps=steps):
                row, = self.run_cdc(f"""
logic a, m, t, u, k, j;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin k <= !k; j <= k; m <= a; end
always_ff @(posedge clk_b) begin {steps} end
""", extended=False)
                self.assertEqual((row["dest"], row["category"], row["rule"]), ("top.m", *expected))

    def test_first_stage_that_holds_its_value(self):
        """Its enable can be a mux of a net or a variable. No logic may feed the value back."""
        holds, fed_back = ("CAUTION", "Ac_cdc02"), ("VIOLATION", "Ac_cdc05")
        for steps, expected in (
            ("n = k ? a : m;", holds), ("n = m; if (k) n = a;", holds), ("if (k) n = a; else n = m;", holds),
            ("n = m; if (k) n = a; if (j) n = m;", holds),
            ("n = k ? a : !m;", fed_back), ("n = k ? a : m ^ j;", fed_back), ("n = m ? a : j;", fed_back),
            ("n = !m; if (k) n = a;", fed_back), ("n = m; if (m) n = a;", fed_back),
            ("n = m; if (k) n = a & m;", fed_back),
        ):
            for body in (f"always_comb begin {steps} end always_ff @(posedge clk_b) m <= n;",
                         f"always_ff @(posedge clk_b) begin {steps} m <= n; end"):
                with self.subTest(body=body):
                    row, = self.run_cdc(f"""
logic a, m, n, k, j;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin k <= !k; j <= k; q <= m; end
{body}
""", extended=False)
                    self.assertEqual((row["dest"], row["category"], row["rule"], row["sync_stages"]),
                                     ("top.m", *expected, 2))

    def test_variable_filled_in_parts(self):
        """Writes to different parts of a variable copy what they store. The variable is no stage."""
        fills = (
            ("for (int i = 0; i < 4; i++) t[i] = v[i];", True),
            ("for (int i = 0; i < 4; i++) t[3 - i] = v[i];", True),
            ("foreach (t[i]) t[i] = v[3 - i];", True),
            ("t[1:0] = v[1:0]; t[3:2] = v[3:2];", True),
            ("t[1:0] = v[1:0]; for (int i = 2; i < 4; i++) t[i] = v[i];", False), # a loop has no known part
            ("for (int i = 0; i < 4; i++) t[i] = v[i] ^ v[3 - i];", False),
            ("t = 0; t[pick] = v[0];", False),
        )
        for fill, copies in fills:
            for declare in ("automatic logic [3:0] t, w;", ""):
                for reset, second in (("", False), ("", True), ("if (!rst_n) begin s <= 0; y <= 0; end else", True)):
                    for first in (True, False):
                        steps = "s <= t; y <= s;" if first else "s <= a; y <= t;"
                        if second:
                            steps = "w = t; " + steps.replace("<= t", "<= w")
                        with self.subTest(fill=fill, declare=declare, reset=reset, first=first, second=second):
                            rows = self.run_cdc(f"""
logic [3:0] a, s, y{"" if declare else ", t, w"};
logic [1:0] pick;
always_ff @(posedge clk_a) a <= {{a[2:0], d}};
always_ff @(posedge clk_b) pick <= {{pick[0], e}};
always_ff @(posedge clk_b{" or negedge rst_n" if reset else ""}) {reset} begin
  {declare} {fill.replace("v", "a" if first else "s")} {steps}
end
""", extended=False)
                            row, = [c for c in rows if c["source"] == "top.a"]
                            self.assertEqual((row["dest"], row["category"], row["rule"]),
                                             ("top.s", "CAUTION", "Ac_cdc04") if copies else
                                             ("top.s", "CAUTION", "Ac_cdc02") if first else
                                             ("top.s", "VIOLATION", "Ac_cdc01"))

    def test_loop_copy_read_in_parts(self):
        """`t[i] = s[i]` keeps each element in its place, so different parts of `t` read different bits of `s`."""
        copy = "for (int i = 0; i < 4; i++) t[i] = s[i];"
        halves = "y[1:0] <= t[1:0]; y[3:2] <= t[3:2];"
        for shape, fill, read, expected in (
            ("[3:0]", copy, halves, ("CAUTION", "Ac_cdc04")),
            ("[3:0]", "foreach (t[i]) t[i] = s[i];", halves, ("CAUTION", "Ac_cdc04")),
            ("[3:0]", "for (int i = 0; i < 4; i++) begin w[i] = s[i]; t[i] = w[i]; end", halves,
             ("CAUTION", "Ac_cdc04")),
            ("[3:0][1:0]", copy, halves, ("CAUTION", "Ac_cdc04")),
            ("[3:0][1:0]", "foreach (t[i, j]) t[i][j] = s[i][j];", halves, ("CAUTION", "Ac_cdc04")),
            ("[3:0]", copy, "y[1:0] <= t[1:0]; y[3:2] <= t[1:0];", ("VIOLATION", "Ac_cdc05")),
            ("[3:0]", copy, "y <= t; w <= t;", ("VIOLATION", "Ac_cdc05")),
        ):
            with self.subTest(shape=shape, fill=fill, read=read):
                rows = self.run_cdc(f"""
logic {shape} a, s, y, w; assign q = ^y, r = ^w;
always_ff @(posedge clk_a) a <= {{a, d}};
always_ff @(posedge clk_b) begin
  automatic logic {shape} t{", w" if "w[i]" in fill else ""}; {fill} s <= a; {read}
end
""", extended=False)
                row, = [c for c in rows if c["source"] == "top.a"]
                self.assertEqual((row["dest"], row["category"], row["rule"]), ("top.s", *expected))

    def test_increment_is_a_write(self):
        for count in ("cnt++;", "cnt += 1;", "cnt = cnt + 1;", "if (d) --cnt;"):
            with self.subTest(count=count):
                rows = self.run_cdc(f"""
logic [1:0] cnt;
always_ff @(posedge clk_a) {count}
always_ff @(posedge clk_b) q <= cnt[0];
""", extended=False)
                self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows if c["rule"] == "Ac_cdc01"],
                                 [("top.cnt", "top.q", "VIOLATION")])

    def test_long_block_keeps_its_crossings(self):
        """Past some length the order of the statements no longer counts."""
        steps = "".join(f"if (w[{i}]) t = t ^ v[{i}];\n" for i in range(300))
        for block in (steps, f"for (int i = 0; i < 2; i++) begin {steps} end"):
            rows = self.run_cdc(f"""
logic [299:0] w, v;
logic t;
always_ff @(posedge clk_a) begin w <= {{w[298:0], d}}; v <= {{v[298:0], e}}; end
always @(posedge clk_b) begin t = 0; {block} q <= t; end
""", extended=False)
            self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows],
                             [("top.v", "top.q", "VIOLATION"), ("top.w", "top.q", "VIOLATION")])

    def test_level_sensitive_block_shares_a_register(self):
        """A plain always block can write what a flop writes. The flop still crosses."""
        loop = "for (int i = 0; i < 4; i++) m[i] <= 0;"
        for store, write, read, clears in (
            ("m", "m", "m", ("m <= 0;",)),
            ("m [4]", "m[0]", "m[0]", ("m[0] <= 0;", loop)),
            ("m [4]", "m[{e, d}]", "m[0]", ("m[0] <= 0;", loop)),
            ("m [4]", "m[{e, d}]", "m[{e, d}]", ("m[0] <= 0;", loop)),
        ):
            for clear in clears:
                with self.subTest(write=write, read=read, clear=clear):
                    rows = self.run_cdc(f"""
logic {store};
always @(posedge clk_a) if (e) {write} <= d;
always @(sel) if (sel) {clear}
always_ff @(posedge clk_b) q <= {read};
""", extended=False)
                    self.assertEqual([(c["dest"], c["category"], c["sync_type"]) for c in rows],
                                     [("top.q", "VIOLATION", "none")])

    def test_blocks_name_their_registers_alike(self):
        """The register that a name means depends on the block that reads it."""
        launch = "logic a, b; if (1) begin : g always_ff @(posedge clk_a) begin a <= d; b <= e; end end\n"
        other = "always_ff @(posedge clk_a) begin logic a; a <= sel; r <= a; end\n"
        chain = "always_ff @(posedge clk_b) begin logic [2:0] s; s <= {s[1:0], a}; q <= s[2]; end\n"
        gate = "always_ff @(posedge clk_b) begin logic s; s <= b; r <= s & sel; end\n"
        both = {(f"top.g.{source}", "top.s", "VIOLATION", "none") for source in "ab"}
        for body, expected in (
            (launch + other + "always_ff @(posedge clk_b) q <= a;", {("top.g.a", "top.q", "VIOLATION", "none")}),
            (launch + chain, {("top.g.a", "top.s", "INFO", "n_ff")}),
            (launch + gate, {("top.g.b", "top.s", "VIOLATION", "none")}),
            # The report cannot tell the two registers apart, so it matches no synchronizer.
            (launch + chain + gate, both), (launch + gate + chain, both),
        ):
            for extended in (False, True):
                with self.subTest(body=body, extended=extended):
                    rows = self.run_cdc(body, extended=extended)
                    self.assertEqual({(c["source"], c["dest"], c["category"], c["sync_type"]) for c in rows}, expected)

    def test_masked_write_that_never_takes_the_word(self):
        """The loop over a write mask does not hide that the write enable excludes a source."""
        for enable, expected in (("0", []), ("1", [("top.w", "VIOLATION")])):
            with self.subTest(enable=enable):
                rows = self.run_cdc(f"""
logic [3:0] m [2], w, b, data;
logic mode, we;
always_ff @(posedge clk_a) w <= {{w[2:0], d}};
always_ff @(posedge clk_b) begin b <= {{b[2:0], e}}; mode <= sel; end
always_comb begin
    we = 0; data = 0;
    if (mode) begin we = 1; data = b; end
    else begin we = {enable}; data = w; end
end
always @(posedge clk_b)
    if (we) for (int i = 0; i < 2; i++) if (b[i]) m[sel][i*2 +: 2] <= data[i*2 +: 2];
always_ff @(posedge clk_b) q <= ^m[e];
""")
                self.assertEqual([(c["source"], c["category"]) for c in rows], expected)

    def test_two_lanes_of_a_shift_register_copy_one_bit(self):
        """Two chains for one source bit merit a review, also when one register holds the chains."""
        for store, write, read in (
            ("logic [1:0] s0, s1;", "s0 <= {lanes}; s1 <= s0;", "s1"),
            ("logic [1:0] s [2];", "s[0] <= {lanes}; s[1] <= s[0];", "s[1]"),
            ("logic [1:0][1:0] s;", "s <= {{s[0], {lanes}}};", "s[1]"),
            ("logic [3:0] s;", "s <= {{s[1:0], {lanes}}};", "s[3:2]"),
            ("logic [1:0] s [2];", "s[0] <= {{s[0][0], {one}}}; s[1] <= {{s[1][0], {two}}};", "{s[1][1], s[0][1]}"),
            ("logic [1:0] s0, s1;", "if (sel) begin s0 <= {lanes}; s1 <= s0; end", "s1"),
            ("logic [1:0][1:0] s;", "if (sel) s <= {{s[0], {lanes}}};", "s[1]"),
            ("logic [3:0] s;", "if (sel) s <= {{s[1:0], {lanes}}};", "s[3:2]"),
            ("logic [1:0] s [3];", "s[0] <= {lanes}; s[1] <= s[0]; s[2] <= s[1];", "s[2] ^ s[1]"),
            ("logic [5:0] s;", "s <= {{s[3:0], {lanes}}};", "s[5:4] ^ s[3:2]"),
        ):
            for one, two, expected in (("a[0]", "a[0]", "Ac_cdc03"), ("a[0]", "a[1]", "Ac_cdc04")):
                with self.subTest(write=write, two=two):
                    rows = self.run_cdc(f"""
logic [1:0] a;
{store}
always_ff @(posedge clk_a) a <= {{d, e}};
always_ff @(posedge clk_b) begin {write.format(lanes=f"{{{two}, {one}}}", one=one, two=two)} end
assign {{q, r}} = {read};
""")
                    self.assertEqual([(c["category"], c["rule"]) for c in rows], [("CAUTION", expected)])

    def test_two_signals_in_one_shift_register(self):
        """Two signals meet where logic takes both, and not because one register synchronizes them."""
        for store, write, read in (
            ("logic [1:0] s0, s1;", "s0 <= {b, a}; s1 <= s0;", "s1"),
            ("logic [1:0] s [2];", "s[0] <= {b, a}; s[1] <= s[0];", "s[1]"),
            ("logic [1:0] s [3];", "s[0] <= {b, a}; for (int i = 1; i < 3; i++) s[i] <= s[i-1];", "s[2]"),
            ("logic [1:0][1:0] s;", "s <= {s[0], b, a};", "s[1]"),
            ("logic [1:0][1:0] s;", "s[0] <= {s[0][0], a}; s[1] <= {s[1][0], b};", "{s[1][1], s[0][1]}"),
            ("logic [3:0] s;", "s <= {s[1:0], b, a};", "s[3:2]"),
            ("logic [5:0] s;", "s <= {b, a, s[5:2]};", "s[1:0]"),
            ("logic [0:5] s;", "s <= {s[2:5], b, a};", "s[0:1]"),
            ("logic [0:2] s, u;", "s <= {s[1:2], a}; u <= {u[1:2], b};", "{u[0], s[0]}"),
            ("logic [3:0] s; wire [1:0] in = {b, a};", "{t, s} <= {s, in};", "t"),
            ("logic [3:0] s, s_d; assign s_d = {s[1:0], b, a};", "s <= s_d;", "s[3:2]"),
        ):
            for sink, expected in (("{r, q} = t", ("INFO", "Ac_cdc01")), ("q = t[1] & t[0]", ("CAUTION", "Ac_cdc03"))):
                with self.subTest(store=store, write=write, sink=sink):
                    rows = self.run_cdc(f"""
logic a, b;
logic [1:0] t;
{store}
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin {write} end
{"" if read == "t" else f"assign t = {read};"}
assign {sink};
""", extended=False)
                    self.assertEqual([(c["category"], c["rule"]) for c in rows], [expected] * 2)
        for store, write, read in (
            ("[2:0] s [2]", "s[0] <= {c, b, a}; s[1] <= s[0];", "s[1]"),
            ("[1:0][2:0] s", "s <= {s[0], c, b, a};", "s[1]"),
            ("[5:0] s", "s <= {s[2:0], c, b, a};", "s[5:3]"),
        ):
            with self.subTest(store=store, write=write):
                rows = self.run_cdc(f"""
logic a, b, c;
logic {store};
wire [2:0] t = {read};
always_ff @(posedge clk_a) begin a <= d; b <= e; c <= sel; end
always_ff @(posedge clk_b) begin {write} end
assign {{q, r}} = {{t[2], t[1] & t[0]}};
""", extended=False)
                self.assertEqual({c["source"]: (c["category"], c["rule"]) for c in rows},
                                 {"top.a": ("CAUTION", "Ac_cdc03"), "top.b": ("CAUTION", "Ac_cdc03"),
                                  "top.c": ("INFO", "Ac_cdc01")})
        lane = "for (genvar i = 0; i < 2; i++) begin : g always_ff @(posedge clk_b) begin {} end end"
        word = "always_ff @(posedge clk_b) begin {} end"
        for store, form, write, read in (
            ("[1:0] s [2]", lane, "s[0][i] <= in[i]; s[1][i] <= s[0][i];", "s[1]"),
            ("[1:0][1:0] s", lane, "s[0][i] <= in[i]; s[1][i] <= s[0][i];", "s[1]"),
            ("[3:0] s", lane, "s[i] <= in[i]; s[i+2] <= s[i];", "s[3:2]"),
            ("[1:0][1:0] s", lane, "s[i] <= {s[i][0], in[i]};", "{s[1][1], s[0][1]}"),
            ("[3:0] s", word, "for (int i = 0; i < 4; i++) s[i] <= i < 2 ? in[i] : s[i-2];", "s[3:2]"),
            # The two stages move by different distances.
            ("[5:0] s", word, "s[1:0] <= in; s[5:4] <= s[1:0]; s[3:2] <= s[5:4];", "s[3:2]"),
        ):
            with self.subTest(store=store, write=write):
                rows = self.run_cdc(f"""
logic a, b;
wire [1:0] in = {{b, a}};
logic {store};
always_ff @(posedge clk_a) begin a <= d; b <= e; end
{form.format(write)}
wire [1:0] t = {read};
assign q = t[1] & t[0];
""", extended=False)
                self.assertEqual([(c["category"], c["rule"]) for c in rows], [("CAUTION", "Ac_cdc03")] * 2)
        # This loop hides which lanes a bit takes: here two of them, while one is read.
        rows = self.run_cdc("""
logic a, b;
wire [2:0] in = {b, a, a};
logic [5:0] s;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) for (int i = 0; i < 6; i++) s[i] <= i < 3 ? in[i] : s[i-3];
assign q = s[3];
""", extended=False)
        self.assertEqual([(c["category"], c["rule"]) for c in rows], [("CAUTION", "Ac_cdc03")] * 2)

    def test_first_stage_of_several_registers(self):
        """Registers with bits of their own in the first stage are as clean as behind a wire."""
        for first, expected in (
            ("s <= {a, b};", ("INFO", 2)),
            ("s[1] <= a; s[0] <= b;", ("INFO", 2)),
            ("if (sel) s <= {a, b};", ("INFO", 2)),
            ("s <= {a & b, b};", ("VIOLATION", None)),
            ("if (r) s <= {a, b}; else s <= {b, a};", ("VIOLATION", None)),
            ("s <= {a, b}; if (b) s[1] <= 1;", ("VIOLATION", None)),
        ):
            with self.subTest(first=first):
                rows = self.run_cdc(f"""
logic a, b;
logic [1:0] s, t;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin {first} t <= s; r <= sel; end
assign q = t[0];
""", extended=False)
                self.assertEqual({(c["category"], c.get("sync_stages")) for c in rows if c["dest"] == "top.s"},
                                 {expected})

    def test_first_stage_of_two_parts_of_one_array(self):
        """Flops that share the name of an array are as many inputs as two registers with names of their own."""
        fields = ("struct {{logic [{0}:0] x, y;}} v[2]; "
                  "always_ff @(posedge clk_a) begin ONE <= {{2{{d}}}}; TWO <= {{e, d}}; end")
        packed = fields.replace("struct", "struct packed")
        lanes = ("logic [{0}:0] v[2]; for (genvar i = 0; i < 2; i++) begin : g "
                 "always_ff @(posedge clk_a) v[i] <= {{e, d}}; end")
        plain = "logic [{0}:0] a, b; always_ff @(posedge clk_a) begin a <= {{2{{d}}}}; b <= {{e, d}}; end"
        bad = {("VIOLATION", None)}
        for width, load, expected in (
            (1, "if (r) s <= ONE; else s <= TWO;", bad),
            (1, "s <= ONE; if (r) s <= TWO;", bad),
            (1, "case (r) 0: s <= ONE; default: s <= TWO; endcase", bad),
            (2, "if (r) s <= ONE; else s <= TWO;", bad),
            (1, "if (r) s <= ONE; else s <= ONE;", {("INFO", 2)}),
            (1, "if (r) s <= ONE; else s <= 0;", {("INFO", 2)}),
            (2, "s[0] <= ONE[0]; s[1] <= TWO[1];", None),
            # A branch that is never taken is no input.
            (1, "case (P) 0: s <= ONE; default: s <= TWO; endcase", {("INFO", 2)}),
            (1, "s <= ONE; case (P) 0: s <= TWO; endcase", {("INFO", 2)}),
            (1, "if (n + 1 < k) case (P) 0: s <= ONE; default: s <= TWO; endcase", {("INFO", 2)}),
            (1, "if (n + 1 < k) case (I) 0: s <= ONE; default: s <= TWO; endcase", {("INFO", 2)}),
            (1, "if (n + 1 < k) case (I) inside [2:3]: s <= ONE; default: s <= TWO; endcase", {("INFO", 2)}),
            (1, "if (tied) s <= ONE; else s <= TWO;", {("INFO", None), ("INFO", 2)}),
            (2, "case (P) 0: s <= {ONE[1], TWO[0]}; default: s <= {TWO[1], ONE[0]}; endcase", {("CAUTION", 2)}),
            (2, "case (I) 0: s <= {ONE[1], TWO[0]}; default: s <= {TWO[1], ONE[0]}; endcase", {("CAUTION", 2)}),
        ):
            verdicts = []
            for declared, one, two in ((plain, "a", "b"), (fields, "v[0].x", "v[0].y"), (fields, "v[0].x", "v[1].x"),
                                       (packed, "v[0].x", "v[0].y"), (packed, "v[1].y", "v[0].x"),
                                       (lanes, "v[0]", "v[1]")):
                text = (declared.format(width - 1) + f" localparam P = 1; localparam int I = 1; wire tied = 0; "
                        f"logic [{width - 1}:0] s, t; logic [7:0] n, k; "
                        f"always_ff @(posedge clk_b) begin {load} t <= s; r <= sel; n <= k; k <= k + 3; end "
                        "assign q = ^t;")
                rows = self.run_cdc(text.replace("ONE", one).replace("TWO", two), extended=False)
                verdicts.append({(c["category"], c.get("sync_stages")) for c in rows if c["dest"] == "top.s"})
                with self.subTest(load=load, one=one, two=two, declared=declared):
                    self.assertEqual(verdicts[-1], expected or verdicts[0])

    def test_first_stage_of_two_bits_of_one_register(self):
        """Two bits of a word that one block writes are as many inputs as two registers."""
        word = "logic [3:0] v; always_ff @(posedge clk_a) v <= {d, e, ~d, ~e};"
        rows = "logic v[4]; always_ff @(posedge clk_a) for (int i = 0; i < 4; i++) v[i] <= d ^ (e & i[0]);"
        gray = ("logic [3:0] n, v; wire [3:0] m = n + 1; always_ff @(posedge clk_a or negedge rst_n) "
                "if (!rst_n) begin n <= 0; v <= 0; end else begin n <= m; v <= m ^ (m >> 1); end")
        for source in (word, rows, gray):
            for width, mixture, load in (
                (1, True, "if (r) s <= v[0]; else s <= v[1]; t <= s;"),
                (1, True, "case (n2) 0: s <= v[0]; 1: s <= v[1]; default: s <= v[2]; endcase t <= s;"),
                (2, True, "s[1] <= v[3]; if (r) s[0] <= v[0]; else s[0] <= v[1]; t <= s;"),
                (2, True, "if (r) s <= {v[1], v[0]}; else s <= {v[0], v[1]}; t <= s;"),
                (2, True, "if (r) s <= {s[0], v[0]}; else s <= {s[0], v[1]}; t <= s[1];"),
                (1, False, "if (r) s <= v[1]; else s <= v[1]; t <= s;"),
                (1, False, "if (r) s <= v[1]; t <= s;"),
                (2, False, "s[0] <= v[1]; s[1] <= v[0]; t <= s;"),
                (2, False, "for (int i = 0; i < 2; i++) s[i] <= v[1 - i]; t <= s;"),
                # What a tied wire or a later write drops is no input.
                (1, False, "if (tied) s <= v[0]; else s <= v[1]; t <= s;"),
                (1, False, "s <= v[0]; s <= v[1]; t <= s;"),
                (1, False, "if (sel) begin if (!sel) s <= v[1]; end else if (sel) s <= v[0]; t <= s;"),
                (2, False, "if (tied) s <= {s[0], v[0]}; else s <= {s[0], v[1]}; t <= s[1];"),
            ):
                with self.subTest(source=source, load=load):
                    found = self.run_cdc(f"""
{source}
wire tied = 0;
logic [{width - 1}:0] s, t;
logic [1:0] n2;
always_ff @(posedge clk_b) begin {load} r <= sel; n2 <= n2 + 1; end
assign q = ^t;
""", extended=False)
                    verdicts = {c["category"] for c in found if c["dest"] == "top.s"}
                    self.assertTrue(verdicts)
                    self.assertEqual(verdicts == {"VIOLATION"}, mixture)
                    if source == gray and not mixture:
                        self.assertEqual(verdicts, {"INFO"})

    def test_deselected_bits_behind_wide_logic(self):
        """The size of an enable does not hide that a tied wire drops one of the inputs."""
        for declared, a, b in (("logic [7:0] v; always_ff @(posedge clk_a) v <= {v, d};", "v[3:0]", "v[7:4]"),
                               ("logic [3:0] a, b; always_ff @(posedge clk_a) begin a <= {a, d}; b <= {b, e}; end",
                                "a", "b")):
            for enable in ("x == y", "x > y", "^x", "x + y > 77"):
                with self.subTest(a=a, enable=enable):
                    rows = self.run_cdc(f"""
{declared}
wire tied = 0;
logic [31:0] x, y;
logic [3:0] s, t;
always_ff @(posedge clk_b) begin
    x <= x + 1; y <= y + 3; t <= s;
    if ({enable}) begin if (tied) s <= {a}; else s <= {b}; end
end
assign q = ^t;
""", extended=False)
                    verdicts = {c["category"] for c in rows if c["dest"] == "top.s"}
                    self.assertIn("CAUTION", verdicts)
                    self.assertNotIn("VIOLATION", verdicts)

    def test_fixed_words_of_a_fifo(self):
        """The read pointer may choose between fixed words of a memory, so that is no VIOLATION as for other registers."""
        for load in (
            "if (r) s <= mem[0]; else s <= mem[1];",
            "if (rg != w2) case (rp[1:0]) 0: s <= mem[0]; 1: s <= mem[1]; 2: s <= mem[2]; default: s <= mem[3]; "
            "endcase",
        ):
            for write, second, expected, *change in (
                ("mem[wp[1:0]] <= {8{e}};", "t <= s;", ("CAUTION", "Ac_cdc04")),
                ("mem[wp[1:0]] <= {8{e}};", "", ("INFO", "Ac_cdc01")),
                # The address of these is not that of the register.
                ("mem <= next;", "t <= s;", ("CAUTION", "Ac_cdc04")),
                ("mem <= next;", "t <= s;", ("CAUTION", "Ac_cdc04"), "gated clock"),
                ("mem <= next;", "t <= s;", ("CAUTION", "Ac_cdc04"), "Johnson pointers"),
                ("case (wp[1:0]) 0: mem[0] <= {8{e}}; 1: mem[1] <= {8{e}}; 2: mem[2] <= {8{e}}; "
                 "default: mem[3] <= {8{e}}; endcase", "t <= s;", ("CAUTION", "Ac_cdc04")),
            ):
                with self.subTest(load=load, write=write, second=second, change=change):
                    code = ("{{{0}g[1:0], ~{0}g[2]}}" if "Johnson pointers" in change
                            else "({0}p + 3'd1) ^ (({0}p + 3'd1) >> 1)")
                    rows = self.run_cdc(f"""
logic [7:0] mem[4], next[4], s, t;
logic [2:0] wp, wg, rp, rg, w1, w2, g1, g2;
logic open;
wire push = d && wg != {{~g2[2:1], g2[0]}};
always_comb begin next = mem; next[wp[1:0]] = {{8{{e}}}}; end
always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin wp <= 0; wg <= 0; g1 <= 0; g2 <= 0; end
    else begin
        g1 <= rg; g2 <= g1;
        if (push) begin
            wp <= wp + 1; wg <= {code.format("w")};
        end
    end
always_latch if (!clk_a) open = push;
wire gated = clk_a & open;
always_ff @(posedge {"gated" if "gated clock" in change else "clk_a"}) if (push) begin {write} end
always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) begin rp <= 0; rg <= 0; w1 <= 0; w2 <= 0; end
    else begin
        w1 <= wg; w2 <= w1;
        if (rg != w2) begin rp <= rp + 1; rg <= {code.format("r")}; end
    end
always_ff @(posedge clk_b) begin r <= sel; {load} {second} end
assign q = ^{"t" if second else "s"};
""", extended=False)
                    self.assertEqual([(c["category"], c["rule"]) for c in rows if c["dest"] == "top.s"], [expected])

    def test_array_written_in_a_loop(self):
        """A loop that writes each element is no memory. One with a runtime address is, and stays a CAUTION."""
        for write, category in (
            ("for (int i = 0; i < 4; i++) v[i] <= a[i];", "VIOLATION"),
            ("if (e) for (int i = 0; i < 4; i++) v[i] <= a[i];", "VIOLATION"),
            ("for (int i = 0; i < 4; i++) if (i == 0) v[i] <= d; else v[i] <= v[i - 1];", "VIOLATION"),
            ("v[k] <= a[0];", "CAUTION"),
        ):
            with self.subTest(write=write):
                rows = self.run_cdc(f"""
logic v[4], s, t;
logic [3:0] a;
logic [1:0] k;
always_ff @(posedge clk_a) begin a <= {{a[2:0], d}}; k <= k + 1; end
always_ff @(posedge clk_a) begin {write} end
always_ff @(posedge clk_b) begin if (sel) s <= v[0]; else s <= v[1]; t <= s; end
assign q = t;
""", extended=False)
                self.assertEqual([c["category"] for c in rows if c["dest"] == "top.s"], [category])

    def test_deselected_part_of_an_array_beside_logic(self):
        """What a tied wire deselects does not turn the logic of the other inputs into a mixture."""
        for load, expected in (("if (tied) s <= v[0]; else s <= v[1] & v[2];", ["CAUTION", "CAUTION", "INFO"]),
                               ("if (r) s <= v[0]; else s <= v[1] & v[2];", ["VIOLATION"] * 3)):
            with self.subTest(load=load):
                rows = self.run_cdc(f"""
logic v[3];
wire tied = 0;
logic s, t;
for (genvar i = 0; i < 3; i++) begin : g always_ff @(posedge clk_a) v[i] <= d ^ (e & i[0]); end
always_ff @(posedge clk_b) begin {load} t <= s; r <= sel; end
assign q = t;
""", extended=False)
                self.assertEqual(sorted(c["category"] for c in rows if c["dest"] == "top.s"), expected)

    def test_constant_case(self):
        """Only the arm that always runs counts, in clocked and combinational blocks."""
        for text, expected in (
            ("case (P) 0: s <= a; 1: s <= b; endcase", {"b"}),
            ("case (P) 0: s <= a; endcase if (r) s <= b;", {"b"}),
            ("case (P) 0, 1: s <= a; default: s <= b; endcase", {"a"}),
            ("casez (2'(P)) 2'b1?: s <= a; 2'b0?: s <= b; endcase", {"b"}),
            ("casex (2'(P)) 2'bx1: s <= a; default: s <= b; endcase", {"a"}),
            ("case (1'b1) P == 0: s <= a; P == 1: s <= b; endcase", {"b"}),
            ("case (I) 0: s <= a; default: s <= b; endcase", {"b"}),
            ("case (I + 1) 2: s <= a; default: s <= b; endcase", {"a"}),
            ("case (B) 1'b0: s <= a; default: s <= b; endcase", {"b"}),
            ("case (E) OFF: s <= a; ON: s <= b; endcase", {"b"}),
            ('case (S) "SLOW": s <= a; default: s <= b; endcase', {"b"}),
            ("case (I) inside [0:1]: s <= a; default: s <= b; endcase", {"a"}),
            ("case (I) inside 0, [2:3]: s <= a; default: s <= b; endcase", {"b"}),
            ("case (I) 1: case (P) 0: s <= a; default: s <= b; endcase default: s <= a; endcase", {"b"}),
            ("case (r) 0: s <= a; default: s <= b; endcase", {"a", "b"}),
            ("case (P) r: s <= a; default: s <= b; endcase", {"a", "b"}),
        ):
            for block in ("always_ff @(posedge clk_b) begin {} end",
                          "logic n; always_comb begin n = s; {} end always_ff @(posedge clk_b) s <= n;"):
                with self.subTest(text=text, block=block):
                    body = block.format(text if "always_comb" not in block else text.replace("s <=", "n ="))
                    rows = self.run_cdc(f"""
typedef enum logic [1:0] {{OFF, ON}} mode;
localparam P = 1; localparam int I = 1; localparam bit B = 1; localparam mode E = ON; localparam string S = "FAST";
logic a, b, s, t;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
{body}
always_ff @(posedge clk_b) begin t <= s; r <= sel; end
assign q = t;
""", extended=False)
                    self.assertEqual({c["source"].removeprefix("top.") for c in rows if c["dest"] == "top.s"}, expected)

    def test_loop_that_copies_from_another_domain(self):
        """A single loop with fixed bounds and no jumps has no runtime address."""
        for load, category in (
            ("for (int i = 0; i < 2; i++) s[i] <= v[i];", "CAUTION"),
            ("if (r) for (int i = 0; i < 2; i++) s[i] <= v[1 - i];", "CAUTION"),
            ("if (!rst_n) s <= 0; else for (int i = 0; i < 2; i++) s[i] <= v[i];", "CAUTION"),
            ("for (int i = 0; i < 2; i++) case (I) 0: s[i] <= 0; default: s[i] <= v[i]; endcase", "CAUTION"),
            ("for (int i = 0; i < 2; i++) if (r) s[i] <= v[i]; else s[i] <= v[1 - i];", "VIOLATION"),
            ("s[r] <= v[0]; s[!r] <= v[1];", "VIOLATION"),
        ):
            with self.subTest(load=load):
                rows = self.run_cdc(f"""
localparam int I = 1;
logic v[2];
logic [1:0] s, t;
always_ff @(posedge clk_a) v[0] <= d;
always_ff @(posedge clk_a) v[1] <= e;
always_ff @(posedge clk_b) begin {load} end
always_ff @(posedge clk_b) begin t <= s; r <= sel; end
assign q = ^t;
""", extended=False)
                self.assertEqual([c["category"] for c in rows if c["dest"] == "top.s"], [category] * 2)

    def test_loop_with_one_pass(self):
        for load in ("s[i] <= v[i];", "case (I) 0: s[i] <= 0; default: s[i] <= v[i]; endcase"):
            with self.subTest(load=load):
                row, = self.run_cdc(f"""
localparam int I = 1;
logic v[1];
logic [0:0] s, t;
always_ff @(posedge clk_a) v[0] <= d;
always_ff @(posedge clk_b) begin for (int i = 0; i < 1; i++) {load} t <= s; end
assign q = t;
""", extended=False)
                self.assertEqual((row["category"], row["sync_stages"]), ("INFO", 2))

    def test_constant_case_in_the_loop_of_the_second_stage(self):
        for choice in ("case (I) 0: t[i] <= 0; default: t[i] <= s[3 - i]; endcase", "if (r) t[i] <= s[3 - i];"):
            with self.subTest(choice=choice):
                row, = self.run_cdc(f"""
localparam int I = 1;
logic [3:0] v, s, t;
always_ff @(posedge clk_a) v <= {{v, d}};
always_ff @(posedge clk_b) begin s <= v; r <= sel; for (int i = 0; i < 4; i++) {choice} end
assign q = ^t;
""", extended=False)
                self.assertEqual((row["category"], row["rule"], row["sync_type"]), ("CAUTION", "Ac_cdc04", "two_ff"))

    def test_loop_that_gives_each_bit_an_element(self):
        """One element for each bit is no mixture; two for one bit are."""
        for choice, expected in (("i == 0", "CAUTION"), ("i == 0 && r", "VIOLATION"), ("r", "VIOLATION")):
            with self.subTest(choice=choice):
                rows = self.run_cdc(f"""
logic v[2];
logic [1:0] s, t;
always_ff @(posedge clk_a) v[0] <= d;
always_ff @(posedge clk_a) v[1] <= e;
always_ff @(posedge clk_b) begin
  for (int i = 0; i < 2; i++) if ({choice}) s[i] <= v[1]; else s[i] <= v[0];
  t <= s; r <= sel;
end
assign q = ^t;
""", extended=False)
                self.assertEqual([c["category"] for c in rows if c["dest"] == "top.s"], [expected] * 2)

    def test_shift_register_that_takes_two_parts_of_one_array(self):
        """The first bit is a first stage as any other."""
        for load, expected in (
            ("if (r) s <= {s[0], v[0]}; else s <= {s[0], v[1]};", {("VIOLATION", None)}),
            ("s <= {s[0], v[0]}; if (r) s[0] <= v[1];", {("VIOLATION", None)}),
            ("if (r) s <= {s[0], v[0]};", {("INFO", 2)}),
        ):
            with self.subTest(load=load):
                rows = self.run_cdc(f"""
logic v[2];
logic [1:0] s;
always_ff @(posedge clk_a) v[0] <= d;
always_ff @(posedge clk_a) v[1] <= e;
always_ff @(posedge clk_b) begin {load} r <= sel; end
assign q = s[1];
""", extended=False)
                self.assertEqual({(c["category"], c.get("sync_stages")) for c in rows if c["dest"] == "top.s"},
                                 expected)

    def second(self, stage, extra=""):
        """The verdicts on a and b, which f and g capture. `stage` is what follows, down to s."""
        rows = self.run_cdc(f"""
logic a, b, f, g, k;
logic [1:0] s, x;
always_ff @(posedge clk_a) begin a <= d; b <= e; end
always_ff @(posedge clk_b) begin f <= a; g <= b; k <= sel; end
wire [1:0] w = {{g, f}};
{stage}
assign {{q, r}} = s;
""", extended=False, extra=extra)
        verdicts = {c["source"].removeprefix("top."): c["category"] for c in rows}
        return verdicts["a"], verdicts["b"]

    def test_second_stage_that_can_take_an_input(self):
        """A mux between a first stage and a value from outside is no stage, whichever names the two have."""
        good, bad = ("INFO", "INFO"), ("VIOLATION", "VIOLATION")
        pick = "always_ff @(posedge clk_b) if (sel) s <= {}; else s <= w;"
        net = "wire [3:0] n = {{{}, w}}; always_ff @(posedge clk_b) if (sel) s <= n[3:2]; else s <= n[1:0];"
        extra = """
package p; logic [1:0] v; endpackage
module black(output logic [1:0] z); endmodule
module load(input logic clk, sel, input logic [1:0] i, w, output logic [1:0] o);
always_ff @(posedge clk) if (sel) o <= i; else o <= w; endmodule
"""
        for stage, expected in (
            ("always_ff @(posedge clk_b) begin s <= w; if (sel) s[0] <= d; end", bad),
            ("load u(clk_b, sel, {e, d}, w, s);", bad),
            # Nobody knows when a value without a driver, or with one that svlens does not follow, changes.
            *((form.format(value), bad) for form in (pick, net) for value in ("{e, d}", "x", "p::v")),
            ("black u(x); " + pick.format("x"), bad),
            ("logic [1:0] y = 0; task ld; y <= {e, d}; endtask always_ff @(posedge clk_b) ld(); " + pick.format("y"), bad),
            ("assign io = sel ? 1'b0 : 1'bz; " + net.format("{io, io}"), bad),
            # The input can also select what a mux loads.
            *((form.format("e ? 2'b01 : 2'b10"), bad) for form in (pick, net)),
            ("always_ff @(posedge clk_b) s <= e ? w : 2'b00;", bad),
            # Each lane has a flop of its own.
            ("always_ff @(posedge clk_b) s[1] <= g; always_ff @(posedge clk_b) if (sel) s[0] <= d; else s[0] <= f;",
             ("VIOLATION", "INFO")),
            ("wire [1:0] n = {d, f}; always_ff @(posedge clk_b) s[1] <= g; "
             "always_ff @(posedge clk_b) if (sel) s[0] <= n[1]; else s[0] <= n[0];", ("VIOLATION", "INFO")),
            # A constant is safe, and so is an input in a bit of its own.
            ("always_ff @(posedge clk_b) s <= w;", good),
            (pick.format("2'b10"), good),
            ("always_ff @(posedge clk_b) if (!sel) s <= w; else if (e) s <= 2'b01; else s <= 2'b10;", good),
            ("assign x = 2'b10; " + pick.format("x"), good),
            ("supply0 z; " + pick.format("{z, z}"), good),
            ("supply1 z; " + net.format("{z, z}"), good),
            ("logic [3:0] y; always_ff @(posedge clk_b) y <= {e, d, w}; assign s = y[1:0];", good),
            ("logic [2:0] y; always_ff @(posedge clk_b) y <= {w, d}; assign s = y[2:1];", good),
        ):
            with self.subTest(stage=stage):
                self.assertEqual(self.second(stage, extra=extra), expected)

    def test_stage_written_through_two_targets(self):
        """Two targets with a bit in common are one flop. With data for both, it is a mux and no stage."""
        good, bad = ("INFO", "INFO"), ("VIOLATION", "VIOLATION")
        for stage, expected in (
            ("logic [2:0] y; always_ff @(posedge clk_b) y[0] <= k; assign s = y[2:1]; "
             "always_ff @(posedge clk_b) begin y[2:1] <= w; if (sel) y[1] <= k; end", bad),
            ("logic [1:0][1:0] y; assign s = y[0]; "
             "always_ff @(posedge clk_b) begin y[1:0] <= {k, k, w}; if (sel) y[0][0] <= k; end", bad),
            ("logic [3:0] y; assign s = y[1:0]; "
             "always_ff @(posedge clk_b) begin y[1:0] <= w; if (sel) y[1] <= 1'b0; end", good),
            ("logic [3:0] y; assign s = y[1:0]; "
             "always_ff @(posedge clk_b) begin y[1:0] <= w; y[3:2] <= {k, k}; end", good),
            # The name has a bracket, but no index.
            ("logic [1:0] \\[y ; assign s = \\[y ; always_ff @(posedge clk_b) \\[y <= w;", good),
        ):
            with self.subTest(stage=stage):
                self.assertEqual(self.second(stage), expected)
        loop = ("struct packed {logic v, u;} [2:0] m; assign q = m[2].v; always_ff @(posedge clk_b) "
                "begin m[0].v <= a; for (int i = 1; i < 3; i++) m[i].v <= m[i-1].v; ")
        for first, category in (  # the capture itself, a chain in one vector and one in a loop
            ("struct packed {logic v;} m; always_ff @(posedge clk_b) "
             "begin if (sel) m <= a; else m.v <= d; q <= m; end", "VIOLATION"),
            ("logic [2:0] m; always_ff @(posedge clk_b) m[0] <= a; assign q = m[2]; "
             "always_ff @(posedge clk_b) begin m[2:1] <= m[1:0]; if (sel) m[1] <= k; end", "VIOLATION"),
            (loop + "end", "INFO"),
            (loop + "if (sel) m[1].v <= 1'b0; end", "INFO"),
            (loop + "if (sel) m[1].v <= k; end", "VIOLATION"),
        ):
            with self.subTest(first=first):
                rows = self.run_cdc(f"""
logic a, k;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) k <= sel;
{first}
""", extended=False)
                self.assertEqual([(c["source"], c["category"]) for c in rows], [("top.a", category)])

    def test_lanes_of_a_word_in_registers_of_their_own(self):
        """One of the registers behind a captured word can take another value as well."""
        good, bad = ("CAUTION", "Ac_cdc04"), ("VIOLATION", "Ac_cdc05")
        loop = ("struct packed {{logic v, u;}} [1:0] t; assign {{z, y}} = {{t[1].v, t[0].v}}; always_ff @(posedge clk_b) "
                "begin for (int i = 0; i < 2; i++) begin t[i].v <= m[i]; t[i].u <= k; end {} end")
        rows = ("logic t [2]; assign {{z, y}} = {{t[1], t[0]}}; "
                "always_ff @(posedge clk_b) begin t[0] <= m[0]; t[1] <= {}; end")
        bits = ("logic [1:0] t, l; assign {{z, y}} = t; always_ff @(posedge clk_b) l <= {{k, k}}; "
                "always_ff @(posedge clk_b) for (int i = 0; i < 2; i++) begin t[i] <= m[i]; {} end")
        for second, expected in (
            ("always_ff @(posedge clk_b) {z, y} <= m;", good),
            ("always_ff @(posedge clk_b) begin {z, y} <= m; if (sel) z <= 1'b0; end", good),
            (loop.format(""), good),
            (loop.format("if (sel) t[0].v <= 1'b0;"), good),
            (loop.format("if (sel) t[0].v <= k;"), ("VIOLATION", "Ac_cdc01")),
            (bits.format(""), good),
            (bits.format("if (sel) t[i] <= l[i];"), ("VIOLATION", "Ac_cdc01")),
            (rows.format("m[1]"), good),
            (rows.format("{<<{m[1] ^ k}}"), ("VIOLATION", "Ac_cdc01")),
            ("always_ff @(posedge clk_b) begin {z, y} <= m; if (sel) z <= d; end", bad),
            ("always_ff @(posedge clk_b) begin {z, y} <= m; if (sel) z <= k; end", bad),
            ("always_ff @(posedge clk_b) y <= m[0]; always_ff @(posedge clk_b) if (sel) z <= d; else z <= m[1];", bad),
            ("wire [1:0] n = {d, m[1]}; always_ff @(posedge clk_b) y <= m[0]; "
             "always_ff @(posedge clk_b) if (sel) z <= n[1]; else z <= n[0];", bad),
        ):
            with self.subTest(second=second):
                rows = self.run_cdc(f"""
logic [1:0] v, m;
logic k, y, z;
always_ff @(posedge clk_a) v <= {{e, d}};
always_ff @(posedge clk_b) begin k <= sel; m <= v; end
{second}
assign {{q, r}} = {{z, y}};
""", extended=False)
                self.assertEqual([(c["source"], c["category"], c["rule"]) for c in rows], [("top.v", *expected)])

    def test_reset_of_a_slice(self):
        """`s[1:0] <= '0` makes a flop of the slice. What a bit of it loads is in a flop of its own all the same."""
        good, tapped = ("INFO", "Ac_cdc01", 2), ("VIOLATION", "Ac_cdc05", 2)
        for edge in ("", " or negedge rst_n"):
            for store, reset, load, use, expected in (
                ("logic [2:0] s", "s[1:0] <= '0;", "s[0] <= a; s[1] <= s[0];", "s[1]", good),
                ("logic [2:0] s", "s[1:0] <= '1;", "s[0] <= a; s[1] <= s[0];", "s[1]", good),
                ("logic [2:0] s", "s[1:0] <= '0;", "if (sel) begin s[0] <= a; s[1] <= s[0]; end", "s[1]", good),
                ("logic [3:0] s", "s[1:0] <= '0;", "s[0] <= a; s[2:1] <= s[1:0];", "s[2]", good),
                ("logic [3:0] s", "s[2:0] <= '0;", "s[0] <= a; s[1] <= s[0];", "s[1]", good),
                ("logic [2:0] s", "s[1:0] <= '0;", "s[0] <= a; s[1] <= s[0];", "^s[1:0]", tapped),
            ):
                with self.subTest(edge=edge, reset=reset, load=load, use=use):
                    rows = self.run_cdc(f"""
logic a;
{store};
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b{edge}) if (!rst_n) begin {reset} end else begin {load} end
assign q = {use};
""", extended=False)
                    self.assertEqual([(c["source"], c["dest"], c["category"], c["rule"], c.get("sync_stages"))
                                      for c in rows], [("top.a", "top.s[0]", *expected)])
        # The slice is no source of its own either.
        rows = self.run_cdc("""
logic [2:0] s;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) s[1:0] <= '0; else begin s[0] <= d; s[1] <= e; end
always_ff @(posedge clk_b) {q, r} <= s[1:0];
""", extended=False)
        self.assertEqual({(c["source"], c["dest"], c["category"]) for c in rows},
                         {("top.s[0]", "top.r", "VIOLATION"), ("top.s[1]", "top.q", "VIOLATION")})

    unpacked = """package p;
typedef struct {logic valid, data;} ch_t;
typedef struct {logic [3:0] w; logic v; logic [1:0] r [2];} all_t;
typedef union {logic [7:0] b; logic [3:0] n;} un_t;
endpackage
module take(input logic clk, input p::ch_t i, output logic y); always_ff @(posedge clk) y <= i.data; endmodule
module give(input logic clk, clk2, d, e, output p::ch_t o);
always_ff @(posedge clk) o.valid <= d; always_ff @(posedge clk2) o.data <= e; endmodule
"""

    def test_entries_of_an_array_have_paths_of_their_own(self):
        """A register in an array of arrays or of structs is known by all of its indices."""
        for store, first, other, second in (
            ("logic s [2][2];", "s[0][1]", "s[0][0]", "s[1][1]"),
            ("p::ch_t ch [2];", "ch[0].valid", "ch[0].data", "ch[1].valid"),
            ("p::ch_t v [3][2];", "v[2][0].valid", "v[2][0].data", "v[1][0].valid"),
            ("p::all_t t [2];", "t[0].w", "t[0].v", "t[1].w"),
        ):
            for clock, expected in (("clk_a", [(f"top.{first}", "top.q", "VIOLATION")]), ("clk_b", [])):
                for order in (1, -1):
                    with self.subTest(store=store, clock=clock, order=order):
                        blocks = (f"always_ff @(posedge {clock}) begin {first} <= {{4{{d}}}}; {other} <= {{4{{e}}}}; end",
                                  f"always_ff @(posedge clk_b) {second} <= {{4{{sel}}}};")
                        rows = self.run_cdc(f"""
{store}
{chr(10).join(blocks[::order])}
always_ff @(posedge clk_b) q <= {first};
assign r = {second};
""", extended=False, extra=self.unpacked)
                        self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows], expected)

    def test_unpacked_values_keep_their_parts_apart(self):
        """A pattern, a copy or a port puts each part of an unpacked value where the reader finds it."""
        for value, read in (
            ("p::ch_t x; assign x = '{HIT, MISS};", "x.valid"),
            ("p::ch_t x; assign x = '{data: HIT, valid: MISS};", "x.data"),
            ("p::ch_t x [2]; assign x = '{'{MISS, MISS}, '{HIT, MISS}};", "x[1].valid"),
            ("p::all_t x; assign x = '{w: {MISS, MISS, HIT, MISS}, v: MISS, r: '{{MISS, MISS}, {MISS, MISS}}};", "x.w[1]"),
            ("p::all_t x; assign x = '{w: {4{MISS}}, v: MISS, r: '{{MISS, HIT}, {MISS, MISS}}};", "x.r[0][0]"),
            ("p::all_t x; assign x.w = {4{MISS}}, x.v = MISS, x.r[0] = {2{MISS}}, x.r[1] = {HIT, MISS};", "x.r[1][1]"),
            ("logic s [2][2], x [0:1][1:0]; assign s[0] = '{MISS, MISS}, s[1] = '{HIT, MISS}, x = s;", "x[1][1]"),
        ):
            for hit, miss in ("ac", "ca"):
                with self.subTest(value=value, hit=hit):
                    rows = self.run_cdc(f"""
logic a, c;
{value.replace("HIT", hit).replace("MISS", miss)}
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin c <= e; q <= {read}; end
""", extended=False, extra=self.unpacked)
                    self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows],
                                     [("top.a", "top.q", "VIOLATION")] if hit == "a" else [])
        for ports, source, dest in (
            ("p::ch_t x; assign x = '{c, a}; take u(clk_b, x, q);", "a", "u.y"),
            ("take u(clk_b, p::ch_t'{c, a}, q);", "a", "u.y"),
            ("take u(clk_b, p::ch_t'{a, c}, q);", "", ""),
            ("p::ch_t x [2]; give g0(clk_a, clk_b, d, e, x[0]); give g1(clk_b, clk_a, d, e, x[1]); "
             "always_ff @(posedge clk_b) q <= x[1].data;", "g1.o.data", "q"),
            ("p::ch_t x [2]; give g0(clk_a, clk_b, d, e, x[0]); give g1(clk_b, clk_a, d, e, x[1]); "
             "always_ff @(posedge clk_b) q <= x[1].valid;", "", ""),
            # The members of a union share their bits.
            ("p::un_t x; assign x.n = {4{a}}; always_ff @(posedge clk_b) q <= x.b[0];", "a", "q"),
        ):
            with self.subTest(ports=ports):
                rows = self.run_cdc(f"""
logic a, c;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) c <= e;
{ports}
""", extended=False, extra=self.unpacked)
                self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows],
                                 [(f"top.{source}", f"top.{dest}", "VIOLATION")] if source else [])

    def test_synchronizer_in_an_unpacked_register(self):
        """The stages can be fields or entries of an unpacked value, which is as wide as all of its parts."""
        fields = "typedef struct {logic m, s;} sy_t; sy_t"
        for body, expected in (
            (f"{fields} x; BLOCK begin x.m <= a; x.s <= x.m; end assign q = x.s;", {("x.m", "INFO", "Ac_cdc01", 2)}),
            (f"{fields} x; BLOCK begin x.m <= a; x.s <= x.m & e; end assign q = x.s;",
             {("x.m", "VIOLATION", "Ac_cdc01", None)}),
            (f"{fields} x [2]; BLOCK begin x[0].m <= a; x[0].s <= x[0].m; end "
             "BLOCK begin x[1].m <= b; x[1].s <= x[1].m; end assign q = x[0].s, r = x[1].s;",
             {("x[0].m", "INFO", "Ac_cdc01", 2), ("x[1].m", "INFO", "Ac_cdc01", 2)}),
            ("logic x [2][2]; BLOCK begin x[0][0] <= a; x[0][1] <= x[0][0]; x[1][0] <= b; x[1][1] <= x[1][0] & e; end "
             "assign q = x[0][1], r = x[1][1];",
             {("x[0][0]", "INFO", "Ac_cdc01", 2), ("x[1][0]", "VIOLATION", "Ac_cdc01", None)}),
            ("p::ch_t w, x, y; always_ff @(posedge clk_a) w <= '{d, e}; BLOCK begin x <= w; y <= x; end "
             "assign q = y.valid, r = y.data;", {("x", "CAUTION", "Ac_cdc04", 2)}),
            ("logic x; p::ch_t y; BLOCK begin x <= a; y <= '{x, x}; end assign q = y.valid, r = y.data;",
             {("x", "VIOLATION", "Ac_cdc05", 2)}),
            ("logic x, y [2]; BLOCK begin x <= a; y <= '{x, x}; end assign q = y[0], r = y[1];",
             {("x", "VIOLATION", "Ac_cdc05", 2)}),
        ):
            with self.subTest(body=body):
                rows = self.run_cdc("logic a, b; always_ff @(posedge clk_a) begin a <= d; b <= e; end\n" +
                                    body.replace("BLOCK", "always_ff @(posedge clk_b)"), extended=False,
                                    extra=self.unpacked)
                self.assertEqual({(c["dest"].removeprefix("top."), c["category"], c["rule"], c.get("sync_stages"))
                                  for c in rows}, expected)

    def test_two_blocks_write_one_array(self):
        """Each reader meets the clock of the block that writes its entry, also when loops write the entries."""
        steps = "begin m[{0}] <= {2}; m[{1}] <= m[{0}]; end"
        reset = "if (!rst_n) for (int i = {0}; i <= {1}; i++) m[i] <= 0; else "
        loop = "for (int i = {0}; i <= {1}; i++) m[i] <= {2};"
        for store in ("logic m [4];", "logic [3:0] m;"):
            for one, two in ((reset + steps, reset + steps), (reset + steps, steps), (steps, reset + steps),
                             (loop, loop), (reset + "m[0] <= {2};", loop)):
                for on_b, on_a in ((3, 0), (0, 0), (3, 3)):
                    with self.subTest(store=store, one=one, two=two, on_b=on_b, on_a=on_a):
                        rows = self.run_cdc(f"""
{store}
always_ff @(posedge clk_a) {one.format(0, 1, "d")}
always_ff @(posedge clk_b) {two.format(2, 3, "e")}
always_ff @(posedge clk_b) q <= m[{on_b}];
always_ff @(posedge clk_a) r <= m[{on_a}];
""", extended=False)
                        self.assertEqual({(c["dest"], c["category"]) for c in rows if c["category"] != "INFO"},
                                         {("top.q", "VIOLATION")} if on_b == 0 else
                                         {("top.r", "VIOLATION")} if on_a == 3 else set())

    def test_reset_of_a_part_belongs_to_the_block_that_loads_it(self):
        """Each block clears its part of a payload as a slice, and loads it in a loop."""
        part = ("always_ff @(posedge clk_a) if (!rst_n) w[{0}:{1}] <= 0; "
                "else if (load) for (int i = {1}; i <= {0}; i++) w[i] <= {2};\n")
        rows = self.run_cdc("""
logic req, a1, a2, r1, r2, ack;
logic [3:0] w, x;
wire load = d && req == a2;
always_ff @(posedge clk_a) if (!rst_n) {req, a1, a2} <= 0; else begin a1 <= ack; a2 <= a1; if (load) req <= ~req; end
always_ff @(posedge clk_b) if (!rst_n) {r1, r2, ack} <= 0; else begin r1 <= req; r2 <= r1; ack <= r2; end
always_ff @(posedge clk_b) if (r2 != ack) x <= w;
assign q = ^x;
""" + part.format(1, 0, "e") + part.format(3, 2, "sel"), extended=False)
        self.assertEqual({(c["source"], c["category"], c["hold_check"]["status"]) for c in rows if c["dest"] == "top.x"},
                         {("top.w[*]#1", "INFO", "proven"), ("top.w[*]#2", "INFO", "proven")})

    def test_register_written_in_a_generate_block(self):
        """A generate block around the writer of a register does not change what the register is."""
        ff_a, ff_b = "always_ff @(posedge clk_a) ", "always_ff @(posedge clk_b) "
        clear = "always_ff @(posedge clk_b or negedge {0}) if (!{0}) q <= 0; else q <= d;"
        code = "always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {n, g} <= 0; else begin n <= m; g <= m ^ (m >> 1); end"
        for declarations, writers, expected in (
            ("logic [1:0] a, s0, s1; assign q = ^s1;", [ff_a + "a <= {d, e};", ff_b + "begin s0 <= a; s1 <= s0; end"],
             [("s0", "CAUTION", "Ac_cdc04", "two_ff", 2)]),
            ("logic a; logic [2:0] s; assign q = s[2];", [ff_a + "a <= d;", ff_b + "s <= {s[1:0], a};"],
             [("s", "INFO", "Ac_cdc01", "three_ff", 3)]),
            ("logic [2:0] n, m, g, s0, s1; assign m = n + 3'(d); assign q = ^s1;",
             [code, ff_b + "begin s0 <= g; s1 <= s0; end"], [("s0", "INFO", "Ac_cdc01", "two_ff", 2)]),
            # The words of one register, each by itself or by an index.
            ("logic [1:0] a; logic [3:0] s; assign {q, r} = s[3:2];",
             [ff_a + "a <= {d, e};", ff_b + "begin s[1:0] <= {a[0], a[1]}; s[3:2] <= s[1:0]; end"],
             [("s", "CAUTION", "Ac_cdc04", "two_ff", 2)]),
            ("logic a, b; logic [3:0] s; assign {q, r} = s[3:2];",
             [ff_a + "begin a <= d; b <= e; end", ff_b + "begin s[1:0] <= {b, a}; s[3:2] <= s[1:0]; end"],
             [("s", "INFO", "Ac_cdc01", "two_ff", 2)] * 2),
            ("logic a, b; logic [1:0][1:0] s; assign q = &s[1];",
             [ff_a + "begin a <= d; b <= e; end", ff_b + "for (int i = 0; i < 2; i++) s[i] <= i == 0 ? {b, a} : s[i-1];"],
             [("s", "CAUTION", "Ac_cdc03", "two_ff", 2)] * 2),
            ("logic a [2]; if (1) begin : h always_ff @(posedge clk_a) begin a[0] <= d; a[1] <= e; end end "
             "logic [1:0] s; assign q = s[1];", [ff_b + "for (int i = 0; i < 2; i++) s[i] <= i == 0 ? a[0] : s[i-1];"],
             [("s", "CAUTION", "Ac_cdc04", "two_ff", 2)]), # single bits are no words of a memory
            ("logic [1:0][1:0] a, s0, s1; assign {q, r} = {^s1, s0[1][0]};",
             [ff_a + "a <= {4{d}};", ff_b + "begin for (int i = 0; i < 2; i++) s0[i] <= a[i]; s1 <= s0; end"],
             [("s0", "VIOLATION", "Ac_cdc05", "two_ff", 2)]),
            ("logic c;", [ff_a + "c <= e;", clear.format("c")], [("q", "VIOLATION", "Ac_cdc06", "none", None)]),
            ("logic c0, c1;", ["always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {c1, c0} <= 0; "
                               "else begin c0 <= 1; c1 <= c0; end", clear.format("c1")], []),
            ("logic c;", [ff_a + "c <= e;", "always_ff @(posedge c) q <= d;"],
             [("q", "CAUTION", "Ac_cdc10", "none", None)]),
        ):
            for wrapped in ([], [0], [1], [0, 1]):
                with self.subTest(expected=expected, writers=writers, wrapped=wrapped):
                    blocks = [f"if (1) begin : g{i} {writer} end" if i in wrapped else writer
                              for i, writer in enumerate(writers)]
                    rows = self.run_cdc("\n".join([declarations, *blocks]), extended=False)
                    self.assertEqual([(c["dest"].rsplit(".", 1)[-1], c["category"], c["rule"], c["sync_type"],
                                       c.get("sync_stages")) for c in rows], expected)

    def test_clock_logic_in_generate_blocks(self):
        """Logic in a clock path counts wherever it is written, but not a wire that shares the name of a clock."""
        cells = """
module child(input logic c, d, e, output logic q);
  logic gated; assign gated = c & e;
  always_ff @(posedge gated) q <= d;
endmodule
module mux(input logic a, b, s, output logic y); assign y = s ? b : a; endmodule
module other(input logic c, d, e, output logic q, r);
  logic clk_b; assign clk_b = d & e; assign r = clk_b;
  always_ff @(posedge c) q <= d;
endmodule
module flop(input logic c, d, output logic q); always_ff @(posedge c) q <= d; endmodule
"""
        ff, logic, block = "always_ff @(posedge c) q <= d;", "assign c = clk_a & e;", "if (1) begin : g {} end"
        mux = f"logic c; {block.format('mux u(.a(clk_a), .b(clk_b), .s(e), .y(c));')} {ff}"
        for body, unsafe, *args in (
            (f"logic c; {logic} {ff}", ["top.q"]),
            (f"logic c; {logic} {block.format(ff)}", ["top.g.q"]),
            (f"logic c; {logic} {block.format('flop u(.*);')}", ["top.g.u.q"]),
            (f"logic c; {logic} {block.format('if (1) begin : h flop u(.*); end')}", ["top.g.h.u.q"]),
            (f"logic c; {block.format(logic)} {ff}", ["top.q"]),
            (block.format(f"logic c; {logic} {ff}"), ["top.g.q"]),
            (block.format(f"wire c = clk_a & e; {ff}"), ["top.g.q"]),
            (block.format("child u(.c(clk_a), .*);"), ["top.g.u.q"]),
            (block.format("logic c; assign c = clk_a; " + ff), []),
            (mux, ["top.q"]),
            (mux, [], "--glitch-free-mux-cell", "mux"),
            ("other u(.c(clk_a), .*);", []),
        ):
            for extended in (False, True):
                with self.subTest(body=body, args=args, extended=extended):
                    rows = self.run_cdc(body, *args, extended=extended, extra=cells)
                    self.assertEqual([c["dest"] for c in rows if c["rule"] == "Ac_cdc05"], unsafe)

    def test_clock_that_hides_another_of_its_name(self):
        """An instance in a generate block takes the signal that the block declares, not one of the same name outside."""
        flop = "module flop(input logic c, d, output logic q); always_ff @(posedge c) q <= d; endmodule"
        for declare, pin in (("logic {0}; assign {0} = {1};", "{0}"), ("wire {0} = {1};", "{0}"),
                             ("wire {0} [1]; assign {0}[0] = {1};", "{0}[0]"),
                             ("wire [1:0] {0}; assign {0}[1] = {1};", "{0}[1]")):
            for name, clock, crosses in (("clk_a", "clk_b", True), ("clk_a", "sel", True), ("clk_b", "clk_a", False)):
                with self.subTest(declare=declare, name=name, clock=clock):
                    rows = self.run_cdc(f"""logic a; always_ff @(posedge clk_a) a <= d;
if (1) begin : g {declare.format(name, clock)} flop u(.c({pin.format(name)}), .d(a), .q); end""", extra=flop)
                    self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows],
                                     [("top.a", "top.g.u.q", "VIOLATION")] if crosses else [])

    def test_clock_logic_on_a_part_of_a_net(self):
        """An element or a field of a net counts as a wire of its own would, and says nothing about the rest."""
        mux = "module mux(input logic a, b, s, output logic y); assign y = s ? b : a; endmodule"
        packed = "typedef struct packed {{logic a, b;}} pair_t; pair_t c"
        for logic, clock, other in (
            ("wire [1:0] c; assign c[0] = {}; assign c[1] = clk_b;", "c[0]", "c[1]"),
            ("wire c [2]; assign c[0] = {}; assign c[1] = clk_b;", "c[0]", "c[1]"),
            ("wire [1:0][1:0] c; assign c[1][0] = {}; assign c[1][1] = clk_b;", "c[1][0]", "c[1][1]"),
            (packed + "; assign c.a = {}; assign c.b = clk_b;", "c.a", "c.b"),
            (packed + " [2]; assign c[1].a = {}; assign c[1].b = clk_b;", "c[1].a", "c[1].b"),
            ("wire [2:0] c; assign c[2:1] = {{2{{{}}}}} & 2'b11; assign c[0] = clk_b;", "c[1]", "c[0]"),
            ("wire [1:0] c; assign c = {{clk_b, 1'b1}} & {{1'b1, {}}};", "c[0]", "c[1]"),
            ("wire [1:0] c = {{clk_b, 1'b1}} & {{1'b1, {}}};", "c[0]", "c[1]"),
            ("wire i, j; assign {{i, j}} = {{{}, clk_b}};", "i", "j"),
            ("wire [1:0] c; assign {{c[1], c[0]}} = {{clk_b, {}}};", "c[0]", "c[1]"),
            ("wire i, j; assign {{i, j}} = {{1'b1, clk_b}} & {{{}, 1'b1}};", "i", "j"),
            ("wire [1:0] c; assign c = {{clk_b, {}}};", "c[0]", "c[1]"),
            ("wire [1:0] c = {{clk_b, {}}};", "c[0]", "c[1]"),
            ("wire c [2]; assign c = '{{{}, clk_b}};", "c[0]", "c[1]"),
            ("wire i, j; assign i = {}; assign j = clk_b;", "i", "j"),
        ):
            for driver, unsafe in (("clk_a & e", True), ("clk_a & h", False), ("sel ? clk_a : clk_b", True),
                                   ("w[sel]", True), ("w[one]", False)):
                body = f"""logic h; always_latch if (!clk_a) h = e;
wire [1:0] w = {{clk_a, clk_b}}; wire one; assign one = 1'b1;
{logic.format(driver)}
always_ff @(posedge {clock}) q <= d;
always_ff @(posedge {other}) r <= d;"""
                for extended in (False, True):
                    with self.subTest(logic=logic, driver=driver, extended=extended):
                        rows = [c for c in self.run_cdc(body, extended=extended) if c["rule"] == "Ac_cdc05"]
                        self.assertEqual([(c["source"], c["dest"]) for c in rows],
                                         [("top." + clock, "top.q")] if unsafe else [])
        lanes = """logic [1:0] h; wire [1:0] c; wire k [2];
for (genvar i = 0; i < 2; i++) begin : g
  always_ff @(posedge clk_a) h[i] <= i ? e : sel;
  assign c[i] = clk_a & h[i];
  mux u(.a(clk_a), .b(clk_b), .s(e), .y(k[i]));
  logic s, t; always_ff @(posedge c[i]) s <= d; always_ff @(posedge k[i]) t <= d;
end"""
        for extended in (False, True):
            with self.subTest(extended=extended):
                rows = self.run_cdc(lanes, extended=extended, extra=mux)
                self.assertEqual([(c["source"], c["dest"]) for c in rows if c["rule"] == "Ac_cdc05"],
                                 [("top.c[0]", "top.g[0].s"), ("top.k[0]", "top.g[0].t"),
                                  ("top.c[1]", "top.g[1].s"), ("top.k[1]", "top.g[1].t")])

    def test_clock_logic_in_combinational_blocks(self):
        """An `if` or a `case` in a block selects between clocks as `?:` in an assign does."""
        for body, unsafe in (
            ("c = clk_a;", False),
            ("c = clk_a & e;", True),
            ("c = clk_a & h;", False),
            ("c = sel ? clk_a : clk_b;", True),
            ("begin c = 1'b0; if (e) c = clk_a; end", True),
            ("begin c = 1'b0; if (h) c = clk_a; end", False),
            ("if (sel) c = clk_a; else c = clk_b;", True),
            ("if (sel) begin c = clk_a; i = d; end else begin c = clk_b; i = e; end", True),
            ("case (sel) 1'b0: c = clk_a; default: c = clk_b; endcase", True),
            ("case (h) 1'b0: c = 1'b0; default: c = clk_a; endcase", False),
            ("if (ON) c = clk_a; else c = clk_b;", False),
            ("if (one) c = clk_a; else c = clk_b;", False),
        ):
            for block in ("always_comb", "always @*", "always @(clk_a, clk_b, d, e, h, sel, one)"):
                rtl = f"""localparam bit ON = 1; wire one; assign one = 1'b1;
logic h; always_latch if (!clk_a) h = e;
logic c, i; {block} {body}
always_ff @(posedge c) q <= d;"""
                for extended in (False, True):
                    with self.subTest(block=block, body=body, extended=extended):
                        rows = [c for c in self.run_cdc(rtl, extended=extended) if c["rule"] == "Ac_cdc05"]
                        self.assertEqual([(c["source"], c["dest"]) for c in rows],
                                         [("top.c", "top.q")] if unsafe else [])
        # A loop writes a gate for each lane. Only the enable of lane 1 comes from a latch.
        for net, target, clock in (("logic [1:0] c;", "c[i]", "c[{}]"), ("logic c [2];", "c[i]", "c[{}]"),
                                   ("logic [1:0][1:0] c;", "c[1][i]", "c[1][{}]"),
                                   ("struct packed {logic a, b;} c [2];", "c[i].a", "c[{}].a"),
                                   ("logic [1:0] c;", "c[i +: 1]", "c[{}]")):
            for extended in (False, True):
                with self.subTest(net=net, target=target, extended=extended):
                    rows = self.run_cdc(f"""logic h; always_latch if (!clk_a) h = sel;
wire [1:0] w; assign w = {{h, e}}; {net}
always_comb for (int i = 0; i < 2; i++) {target} = clk_a & w[i];
always_ff @(posedge {clock.format(0)}) q <= d; always_ff @(posedge {clock.format(1)}) r <= d;""", extended=extended)
                    self.assertEqual([(c["source"], c["dest"]) for c in rows if c["rule"] == "Ac_cdc05"],
                                     [("top." + clock.format(0), "top.q")])

    def test_clock_logic_that_cannot_glitch(self):
        """The default checks clear the same gates and inverters as the extended ones, whatever the wire is called."""
        cells = """
module invert(input logic c, d, output logic q);
  wire CLOCK; assign CLOCK = ~c;
  always_ff @(posedge CLOCK) q <= d;
endmodule
"""
        ff = "always_ff @(posedge CLOCK) q <= d;"
        for logic, safe in (
            ("always_ff @(negedge clk_a) h <= e; assign CLOCK = clk_a & h;", True),
            ("always_ff @(posedge clk_a) h <= e; assign CLOCK = clk_a & h;", False),
            ("always_ff @(negedge clk_b) h <= e; assign CLOCK = clk_a & h;", False),
            ("always_ff @(posedge clk_a) h <= e; assign CLOCK = clk_a | h;", True),
            ("always_ff @(negedge clk_a) h <= e; assign CLOCK = clk_a | h;", False),
            ("always_latch if (!clk_a) h = e; assign CLOCK = clk_a & h;", True),
            ("always_latch if (clk_a) h = e; assign CLOCK = clk_a | h;", True),
            ("always_latch if (clk_a) h = e; assign CLOCK = clk_a & h;", False),
            ("assign h = ~clk_a; assign CLOCK = ~h;", True),
            ("assign CLOCK = clk_a & 1'b1;", True),
            ("assign CLOCK = clk_a & e;", False),
            # The same gates in other words
            ("always_latch if (!clk_a) h = e; assign CLOCK = clk_a && h;", True),
            ("always_latch if (!clk_a) h = e; assign CLOCK = clk_a & ~h;", True),
            ("always_latch if (!clk_a) h = e; assign CLOCK = ~(clk_a & h);", True),
            ("always_latch if (clk_a) h = e; assign CLOCK = clk_a | ~h;", True),
            ("always_latch if (!clk_a) w = {e, sel}; assign CLOCK = clk_a & w[1];", True),
            ("always_latch if (clk_a) w = {e, sel}; assign CLOCK = clk_a & w[1];", False),
            ("always_ff @(negedge clk_a) w <= {e, sel}; assign CLOCK = clk_a & w[0];", True),
            ("always_ff @(posedge clk_a) w <= {e, sel}; assign CLOCK = clk_a & w[0];", False),
            ("always_latch if (!clk_a) begin h = e; w = {e, sel}; end assign CLOCK = clk_a & h & (w[0] | w[1]);", True),
            ("always_latch if (!clk_a) h = e; assign CLOCK = clk_a & (h | sel);", False),
            ("always_latch if (!clk_a) if (e) h = 1; else h = 0; assign CLOCK = clk_a & h;", True),
            ("assign i = ~clk_a; always_latch if (i) h = e; assign CLOCK = clk_a & h;", True),
            ("always_latch if (clk_a != 1'b1) h = e; assign CLOCK = clk_a & h;", True),
            ("always_latch case (clk_a) 1'b0: h = e; default: ; endcase assign CLOCK = clk_a & h;", True),
            # A gate behind a gate, with a latch on the clock of either one
            ("always_latch if (!clk_a) w = {e, sel}; assign i = clk_a & w[0]; assign CLOCK = i & w[1];", True),
            ("always_latch if (!clk_a) h = e; assign i = clk_a & h; always_latch if (!i) w = {e, sel}; "
             "assign CLOCK = i & w[1];", True),
            ("always_latch if (!clk_a) h = e; assign i = clk_a & sel; assign CLOCK = i & h;", False),
            # The enable is steady while the clock is high, but it changes with the rising edge
            ("always_latch if (!clk_a) w = {e, sel}; assign CLOCK = clk_a & (clk_a ? w[0] : w[1]);", False),
            ("always_latch if (!clk_a) h = e; assign CLOCK = clk_a ^ h;", False),
            ("always_ff @(negedge clk_a) h <= e; always_ff @(negedge clk_b) i <= sel; "
             "assign CLOCK = (clk_a & h) | (clk_b & i);", False),
            # An asynchronous control moves the enable at any time, whatever its name is
            ("always_ff @(negedge clk_a or negedge rst_n) if (!rst_n) h <= 0; else h <= e; "
             "assign CLOCK = clk_a & h;", False),
            ("always_ff @(negedge clk_a or posedge sel) if (sel) h <= 1; else h <= e; assign CLOCK = clk_a & h;", False),
            ("always_latch if (sel) h = 0; else if (!clk_a) h = e; assign CLOCK = clk_a & h;", False),
            # The enable is an element or a field that no plain name stands for
            ("always_latch if (!clk_a) u[1] = e; assign CLOCK = clk_a & u[1];", True),
            ("always_latch if (clk_a) u[1] = e; assign CLOCK = clk_a & u[1];", False),
            ("always_ff @(negedge clk_a) u[1] <= e; assign CLOCK = clk_a & u[1];", True),
            ("always_ff @(posedge clk_a) u[1] <= e; assign CLOCK = clk_a & u[1];", False),
            ("always_latch if (!clk_a) t[1][0] = e; assign CLOCK = clk_a & t[1][0];", True),
            ("always_ff @(negedge clk_a) t[1][0] <= e; assign CLOCK = clk_a & t[1][0];", True),
            ("always_latch if (!clk_a) s[1].b = e; assign CLOCK = clk_a & s[1].b;", True),
            ("always_ff @(negedge clk_a) s[1].b <= e; assign CLOCK = clk_a & s[1].b;", True),
            ("always_ff @(negedge clk_a or negedge rst_n) if (!rst_n) s[1].b <= 0; else s[1].b <= e; "
             "assign CLOCK = clk_a & s[1].b;", False),
            ("always_latch if (!clk_a) u[1] = e; assign CLOCK = clk_a & u[0];", False),
            # Logic with constants
            ("assign CLOCK = clk_a ^ INV;", True),
            ("assign CLOCK = clk_a == 1'b1;", True),
            ("assign CLOCK = clk_a && 1'b1;", True),
            ("assign CLOCK = ~(clk_a & 1'b1);", True),
            ("assign CLOCK = |clk_a;", True),
        ):
            for name, extended in itertools.product(("clk_g", "gated"), (False, True)):
                with self.subTest(logic=logic, name=name, extended=extended):
                    body = ("parameter INV = 1'b1; logic h, i, u [2]; logic [1:0] w; logic [1:0][1:0] t; "
                            f"struct packed {{logic a, b;}} s [2]; wire CLOCK; {logic} {ff}")
                    rows = self.run_cdc(body.replace("CLOCK", name), extended=extended)
                    self.assertEqual([c["rule"] for c in rows], [] if safe else ["Ac_cdc05"])
        for name in ("clk_g", "gated"):
            with self.subTest(cell=name):
                rows = self.run_cdc("invert u(.c(clk_a), .*);", extended=False, extra=cells.replace("CLOCK", name))
                self.assertEqual(rows, [])
        # A clock that never moves is a finding. The extended checks have a rule of their own for it.
        for extended, rules in ((False, ["Ac_cdc05"]), (True, [])):
            with self.subTest(constant=True, extended=extended):
                rows = self.run_cdc("wire g = clk_a & 1'b0; always_ff @(posedge g) q <= d;", extended=extended)
                self.assertEqual([c["rule"] for c in rows], rules)

    def test_safe_clock_logic_does_not_change_a_payload(self):
        """In the extended checks neither, which review the clock after the transfer."""
        for gate in ("clk_b & l", "clk_b && l", "~(~clk_b | ~l)"):
            for extended in (False, True):
                with self.subTest(gate=gate, extended=extended):
                    rows = self.run_cdc(f"""
logic en, l, g, req, pay, a1, a2, r1, r2, r3;
always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) en <= 0; else en <= sel;
always_latch if (!clk_b) l = en;
assign g = {gate};
always_ff @(posedge clk_a or negedge rst_n)
  if (!rst_n) begin req <= 0; pay <= 0; a1 <= 0; a2 <= 0; end
  else begin a1 <= r3; a2 <= a1; if (e && req == a2) begin req <= ~req; pay <= d; end end
always_ff @(posedge g or negedge rst_n)
  if (!rst_n) begin r1 <= 0; r2 <= 0; r3 <= 0; q <= 0; end
  else begin r1 <= req; r2 <= r1; r3 <= r2; if (r2 ^ r3) q <= pay; end""", extended=extended)
                    self.assertEqual([(c["source"], c["category"], c["sync_type"]) for c in rows if c["dest"] == "top.q"],
                                     [("top.pay", "INFO", "mux_sync")])

    def test_clock_event_with_an_expression(self):
        """Clock logic in the event itself hides no flop. It gives the rows of the same logic on a wire."""
        def rows(event, logic="", extended=False, reset=False):
            head = f"always_ff @({event}" + (" or negedge rst_n) if (!rst_n) {0} <= 0; else" if reset else ")") + " {0} <= {1};"
            found = self.run_cdc(f"""
parameter P = 1'b0;
logic a, b, h, z;
function automatic logic same(logic x); return x; endfunction
{logic}
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) b <= d;
{head.format("q", "a")}
{head.format("r", "b")}
always_ff @(posedge clk_b) z <= r;
""", extended=extended)
            return sorted((c["source"] if c["relationship"] != "not_applicable" else "clock", c["dest"], c["rule"],
                           c["category"], c["hold_check"]["status"] if "hold_check" in c else "") for c in found)

        latch = "always_latch if (!clk_b) h = e;"
        for event, logic, same in (
            ("posedge ~clk_b", "", "negedge clk_b"),
            ("negedge !clk_b", "", "posedge clk_b"),
            ("posedge 1'(clk_b)", "", "posedge clk_b"),
            ("posedge ~(!clk_b)", "", "posedge clk_b"),
            ("posedge (1'b1 ? clk_b : clk_a)", "", "posedge clk_b"),
            ("posedge (clk_b & e)", "wire g; assign g = clk_b & e;", "posedge g"),
            ("negedge (clk_b | e)", "wire g; assign g = clk_b | e;", "negedge g"),
            ("posedge (clk_b & h)", latch + "wire g; assign g = clk_b & h;", "posedge g"),
            ("posedge (e ? clk_a : clk_b)", "wire g; assign g = e ? clk_a : clk_b;", "posedge g"),
            # Logic with constants, and a clocking block, only name the clock in another way.
            ("posedge (clk_b ^ 1'b1)", "", "negedge clk_b"),
            ("negedge (clk_b ^ P)", "", "negedge clk_b"),
            ("posedge {{clk_b}}", "", "posedge clk_b"),
            ("posedge |clk_b", "", "posedge clk_b"),
            ("posedge (clk_b == 1'b1)", "", "posedge clk_b"),
            ("posedge (0:clk_b:0)", "", "posedge clk_b"),
            ("posedge same(clk_b)", "", "posedge clk_b"),
            ("posedge ~(v[1] ^ 1'b1)", "wire [1:0] v; assign v = {clk_b, clk_a};", "posedge v[1]"),
            ("cb", "clocking cb @(posedge clk_b); endclocking", "posedge clk_b"),
            ("cb", "clocking cb @(negedge clk_b); endclocking", "negedge clk_b"),
            ("posedge (clk_b ^ e)", "wire g; assign g = clk_b ^ e;", "posedge g"),
            ("posedge |v", "wire [1:0] v; assign v = {clk_b, clk_a}; wire g; assign g = |v;", "posedge g"),
        ):
            for extended in (False, True):
                for reset in (False, True):
                    with self.subTest(event=event, extended=extended, reset=reset):
                        found = rows(event, logic, extended, reset)
                        self.assertIn(("top.a", "top.q", "Ac_cdc01", "VIOLATION"), [r[:4] for r in found])
                        wanted = rows(same, logic, extended, reset)
                        if event == "cb":  # comes after the updates of its edge, so the hold check does not follow it
                            found, wanted = [r[:4] for r in found], [r[:4] for r in wanted]
                        self.assertEqual(found, wanted)
        # All passes have to agree on what a plain always with a clocking block is, or its synchronizer fails.
        for body in ("always @(cb) begin h <= a; q <= h; end", "always @(cb) h <= a; always @(cb) q <= h;"):
            with self.subTest(body=body):
                found = self.run_cdc("clocking cb @(posedge clk_b); endclocking logic a, h; "
                                     f"always_ff @(posedge clk_a) a <= d; {body}")
                self.assertNotIn("VIOLATION", [c["category"] for c in found])

    def test_clock_among_asynchronous_controls(self):
        """The clock of a block is the event that no `if` in it tests, whatever the names and the order."""
        two = "always_ff @({}) if ({}) q <= 0; else q <= a;"
        gate = [("top.(clk_b&e)", "top.q", "Ac_cdc05")]
        for block, wanted in (
            (two.format("posedge sel or posedge e", "sel"), []),
            (two.format("posedge sel or negedge e", "sel"), []),
            (two.format("negedge sel or negedge e", "~sel"), []),
            (two.format("negedge rst_n or negedge e", "!rst_n"), []),
            (two.format("posedge (sel | d) or posedge e", "sel | d"), []),
            (two.format("posedge (sel | d) or posedge e", "sel || d"), []),
            ("always_ff @(posedge sel or posedge e) if (!sel) q <= a; else q <= 0;", []),
            ("always_ff @(posedge sel or posedge d or posedge e) if (sel) q <= 0; else if (d) q <= 1; else q <= a;", []),
            ("always_ff @(posedge (sel | d) or posedge e) begin if (sel | d) q <= 0; else q <= a; r <= q; end", []),
            (two.format("negedge rst_n or posedge (clk_b & e)", "!rst_n").replace("<= a", "<= d"), gate),
            (two.format("posedge sel or posedge (clk_b & e)", "sel").replace("<= a", "<= d"), gate),
            (two.format("posedge (sel | d) or posedge (clk_b & e)", "sel | d").replace("<= a", "<= d"), gate),
        ):
            launch = f"logic a; always_ff @({'negedge' if 'negedge e' in block else 'posedge'} e) a <= d; "
            for extended in (False, True):
                with self.subTest(block=block, extended=extended):
                    self.assertEqual([(c["source"], c["dest"], c["rule"])
                                      for c in self.run_cdc(launch + block, extended=extended)], wanted)

    def test_enabled_load_beside_an_asynchronous_control(self):
        """A control without a reset name is one too if it only sets the register to a constant."""
        def rows(event, control, value="'0"):
            return [(c["source"], c["dest"], c["rule"], c["category"], c["sync_type"]) for c in self.run_cdc(f"""
logic g, m, s; logic [3:0] w, x; assign q = ^x;
always_ff @(posedge clk_a) begin g <= e; if (!g) w <= {{4{{d}}}}; end
always_ff @(posedge clk_b or {event}) if ({control}) begin m <= 0; s <= 0; end else begin m <= g; s <= m; end
always_ff @(posedge clk_b or {event}) if ({control}) x <= {value}; else if (s) x <= w;""")]

        named = rows("negedge rst_n", "!rst_n")
        self.assertIn(("top.w", "top.x", "Ac_cdc15", "CAUTION", "mux_sync"), named)
        for event, control in (("negedge sel", "!sel"), ("negedge sel", "sel == 1'b0"), ("posedge sel", "sel"),
                               ("posedge ~sel", "~sel")):
            with self.subTest(event=event, control=control):
                self.assertEqual(rows(event, control), named)
        self.assertIn(("top.w", "top.x", "Ac_cdc01", "VIOLATION", "none"), rows("posedge sel", "sel", "{4{e}}"))

    def test_first_stage_has_one_reader(self):
        """A pulse detector, the enable of the stage or other logic on it uses a bit that may not have settled."""
        for chain, use, safe in (
            ("x <= a; y <= x; z <= y;", "x ^ y", False),
            ("x <= a; y <= x; z <= y;", "x != z", False),
            ("x <= a; y <= x; z <= y;", "y ^ z", True),
            ("s <= {s[2:0], a};", "s[0] & e", False),
            ("s <= {s[2:0], a};", "s[0] ^ s[1]", False),
            ("s <= {s[2:0], a};", "^s", False),
            ("s <= {s[2:0], a};", "s[1] ^ s[2]", True),
            ("s <= {s[2:0], a};", "s[1] & ~s[2] | s[3]", True),
            ("if (e) s <= {s[2:0], a};", "s[0]", False),
            ("if (s[0] ^ e) s <= 0; else s <= {s[2:0], a};", "s[3]", False),
            ("if (s[3] & e) s <= 0; else s <= {s[2:0], a};", "s[3]", True),
            ("if (!x | e) x <= a; y <= x; z <= y;", "z", False),
            ("if (z & e) x <= 0; else x <= a; y <= x; z <= y;", "z", True),
            ("foreach (s[i]) s[i] <= i == 0 ? a : s[i-1];", "s[0] & e", False),
            ("foreach (s[i]) s[i] <= i == 0 ? a : s[i-1];", "s[1] & s[3]", True),
        ):
            with self.subTest(chain=chain, use=use):
                rows = self.run_cdc(f"""
logic a, x, y, z;
logic [3:0] s;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin {chain} q <= {use}; end
""", extended=False)
                self.assertEqual({c["category"] == "VIOLATION" for c in rows if c["rule"] != "Ac_cdc12"}, {not safe})

    def test_index_in_the_condition_of_a_stage(self):
        """The index picks the enable or the clear, not the value: the flop still copies the stage before it."""
        plain = "always_ff @(posedge clk_b) s <= a; always_ff @(posedge clk_b) "
        for stages in (
            plain + "if (%s) z <= s;",
            plain + "if (%s) z <= 0; else z <= s;",
            plain + "case (%s) 1'b1: z <= s; default: z <= 0; endcase",
            plain + "begin automatic logic x; x = s; if (%s) z <= x; end",
            "always_ff @(posedge clk_b) if (%s) {z, s} <= {s, a};",
            "always_ff @(posedge clk_b) begin z <= s; if (%s) s <= a; end",
        ):
            for condition in ("v[i]", "!v[sel]", "m[i][1]", "m[i] == v", "v[i +: 2] == 1"):
                with self.subTest(stages=stages, condition=condition):
                    row, = self.run_cdc(f"""
logic a, s, z;
logic [1:0] i;
logic [3:0] v, m[4];
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin i <= {{i[0], e}}; v <= {{v[2:0], sel}}; m[i] <= v; end
{stages % condition}
assign q = z;
""", extended=False)
                    self.assertEqual((row["category"], row["sync_type"], row["sync_stages"]), ("INFO", "two_ff", 2))

    def test_register_that_samples_a_stage(self):
        """A status register copies the stage as the delay flop does. The verdict must not depend on which one is first."""
        level, toggle = "a <= d;", "if (d) begin a <= ~a; pay <= e; end"
        flop = "always_ff @(posedge clk_b) "
        held = ("CAUTION", "Ac_cdc15", "mux_sync")
        for launch, use, expected in (
            (level, "assign q = r2 ^ r3;", ("CAUTION", "Ac_cdc14", "two_ff")),
            (level, flop + "q <= r2 ^ r3;", ("CAUTION", "Ac_cdc14", "two_ff")),
            (toggle, flop + "q <= r2 ^ r3;", ("INFO", "Ac_cdc01", "pulse_sync")),
            (toggle, flop + "q <= r3 ^ r4;", ("INFO", "Ac_cdc01", "pulse_sync")),
            (toggle, flop + "if (r2 != r3) q <= pay;", held),
            (toggle, flop + "if (r4 ^ r3) q <= pay;", held),
            (toggle, flop + "if (r3) q <= pay;", held),
        ):
            source = "top.pay" if "pay;" in use else "top.a"
            for sampler in ("seen <= r2;", "if (sel) seen <= r2;", "if (v[i]) seen <= r2;"):
                for copies in (sampler + " r3 <= r2;", "r3 <= r2; " + sampler):
                    with self.subTest(use=use, copies=copies):
                        rows = self.run_cdc(f"""
logic a, pay, r1, r2, r3, r4, seen;
logic [1:0] i;
logic [3:0] v;
always_ff @(posedge clk_a) {launch}
always_ff @(posedge clk_b) begin i <= {{i[0], sel}}; v <= {{v[2:0], sel}}; end
always_ff @(posedge clk_b) begin r1 <= a; r2 <= r1; {copies} r4 <= r3; end
{use}
assign r = seen;
""", extended=False)
                        self.assertEqual([(c["category"], c["rule"], c["sync_type"]) for c in rows
                                          if c["source"] == source], [expected])

    def test_first_stage_that_a_word_copies(self):
        """Two bits of the second stage that take in the same bit of the first one can settle differently."""
        for load, twice in (
            ("for (int i = 0; i < 4; i++) t[i] = s[0];", True),
            ("foreach (t[i]) t[i] = s[0];", True),
            ("for (int i = 0; i < 4; i++) t[3 - i] = s[1];", True),
            ("for (int i = 0; i < 4; i++) t[i] = i < 2 ? s[0] : 1'b0;", True),
            ("for (int i = 0; i < 4; i++) t[i] = i == 0 ? s[0] : z[i - 1];", False),
            ("for (int i = 0; i < 4; i++) t[i] = s[i / 2];", True),
            ("for (int i = 0; i < 4; i++) t[i] = s[3 - i];", False),
            ("t = copy(s[0]);", True),
            ("spread(s[0], t);", True),
            ("opaque(s[0], t);", None),
            ("t = turn(s);", False),
            ("t = 4'(s[0]);", False),
        ):
            with self.subTest(load=load):
                row, = self.run_cdc(f"""
function automatic logic [3:0] copy(input logic x); return {{4{{x}}}}; endfunction
function automatic logic [3:0] turn(input logic [3:0] x); return {{x[0], x[3:1]}}; endfunction
task automatic spread(input logic x, output logic [3:0] y); y = {{4{{x}}}}; endtask
task automatic opaque(input logic x, output logic [3:0] y); y = {{4{{x}}}}; return; endtask
logic [3:0] a, s, t, z;
always_ff @(posedge clk_a) a <= {{a, d}};
always_ff @(posedge clk_b) s <= a;
always_ff @(posedge clk_b) begin {load} z <= t; end
assign q = ^z;
""", extended=False)
                self.assertEqual((row["category"], row["rule"]),
                                 ("VIOLATION", "Ac_cdc05") if twice else ("CAUTION", "Ac_cdc04"))
                self.assertEqual("could not tell" in row["recommendation"], twice is None)

    def test_copies_of_what_does_not_cross(self):
        """A bit that the first stage takes from its own domain has settled, and may be read twice."""
        for first in ("s[3:2] <= b; s[1:0] <= a;", "s <= {b, a};"):
            for read, twice in (("i < 2 ? i : 2", False), ("i < 2 ? i : 0", True)):
                with self.subTest(first=first, read=read):
                    row, = self.run_cdc(f"""
logic [1:0] a, b;
logic [3:0] s, t, z;
always_ff @(posedge clk_a) a <= {{a[0], d}};
always_ff @(posedge clk_b) begin b <= z[1:0]; {first} end
always_ff @(posedge clk_b) begin for (int i = 0; i < 4; i++) t[i] = s[{read}]; z <= t; end
assign q = ^z;
""", extended=False)
                    self.assertEqual((row["category"], row["rule"]),
                                     ("VIOLATION", "Ac_cdc05") if twice else ("CAUTION", "Ac_cdc04"))

    def test_second_stage_behind_logic_without_a_model(self):
        """What svlens cannot follow matters only if it can depend on the first stage."""
        clear = "always_ff @(posedge clk_b) if (%s) z <= '0; else for (int i = 0; i < 4; i++) z[i] <= s[%s];"
        unknown = "wire w; vendor_cell u(.i(%s), .o(w));"
        note = "could not tell"
        for logic, second, result in (
            ("wire w; and g(w, rst_n, e);", clear % ("!w", "i"), "CAUTION"),
            ("wire w; and g(w, rst_n, e);", clear.replace("clk_b)", "clk_b or negedge w)") % ("!w", "i"), "CAUTION"),
            (unknown % "e", clear % ("w", "i"), "CAUTION"),
            (unknown % "z[0]", clear % ("w", "i"), "CAUTION"),
            ("", clear % ("io", "i"), "CAUTION"),
            ("wire w;", clear % ("w", "i"), "CAUTION"),
            ("", clear % ("$countones({d, e, sel}) == 2", "i"), "CAUTION"),
            ("wire w = e ? w : d;", clear % ("w", "i"), "CAUTION"),
            ("wire w; and g(w, rst_n, e);", clear % ("!w", "0"), "VIOLATION"),
            (unknown % "s[1]", clear % ("w", "i"), "VIOLATION"),
            (unknown % "s[1]" + " wire v; buf g(v, w);", clear % ("v", "i"), "VIOLATION"),
            ("wire x; vendor_cell u(.i(e), .o(x)); vendor_pads all(.*); wire w;", clear % ("w", "i"), note),
            ("logic [3:0] t;", "always_ff @(posedge clk_b) begin t = {<<{s}}; if (e) z <= t; end", note),
            ("logic [1:0] m[8192];", "always_ff @(posedge clk_b) begin for (int i = 0; i < 4; i++) z[i] <= s[i]; "
             "if (e) for (int i = 0; i < 8192; i++) m[i] <= 0; end", note),
        ):
            with self.subTest(logic=logic, second=second):
                row, = self.run_cdc(f"""
logic [3:0] a, s, z;
always_ff @(posedge clk_a) a <= {{a, d}};
always_ff @(posedge clk_b) s <= a;
{logic}
{second}
assign q = ^z;
""", "--ignore-unknown-modules", extended=False)
                self.assertEqual(row["category"], "VIOLATION" if result == "VIOLATION" else "CAUTION")
                self.assertEqual(note in row["recommendation"], result == note)

    def test_loop_that_starts_with_a_concatenation(self):
        for start in ("{x, y} = {d, e}, i = 0", "{x, i} = 0", "{<<{x, y}} = {d, e}, i = 0"):
            with self.subTest(start=start):
                row, = self.run_cdc(f"""
logic a, s, x, y;
int i;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) {{q, s}} <= {{s, a}};
always_comb for ({start}; i < 1; i++) r = x;
""", extended=False)
                self.assertEqual(row["category"], "INFO")

    def test_a_single_reader_beside_another_domain(self):
        other = "always_ff @(posedge clk_c) begin m <= a; r <= m; end"
        # A task that returns early is not expanded. Preserve the undecided fallback.
        for lifetime, leave in (("automatic", ""), ("static", ""), ("automatic", "return;")):
            uncertain = bool(leave)
            body = f"""
task {lifetime} place(input logic x, output logic [3:0] y); y = {{2'b0, x, 1'b0}}; {leave} endtask
logic a, s, m;
logic [3:0] t, z;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) s <= a;
always_ff @(posedge clk_b) begin place(s, t); z <= t; end
assign q = ^z;
"""
            with self.subTest(lifetime=lifetime, leave=leave):
                row, = self.run_cdc(body, extended=False)
                expected = ("CAUTION", "Ac_cdc05") if uncertain else ("INFO", "Ac_cdc01")
                self.assertEqual((row["category"], row["rule"], row["sync_type"]), (*expected, "two_ff"))
                self.assertEqual("could not tell" in row["recommendation"], uncertain)
                rows = self.run_cdc(body + other, extended=False)
                text = {r["dest"]: r["recommendation"] for r in rows}
                note = ("Check that top.z reads no bit of the first stage more than once; "
                        "svlens could not tell. ") if uncertain else ""
                for dest, check in (("top.s", note), ("top.m", "")):
                    self.assertIn(f"independently. {check}This branch has a local chain.", text[dest])

    def test_second_stage_of_a_recognized_source(self):
        """Recognition of the source cannot excuse two reads of a first-stage bit."""
        ring, wrap = "ptr <= {ptr[2:0], ~ptr[3]};", "if (ptr == depth) ptr <= 0; else ptr <= ptr + 1;"
        for lifetime, leave in (("automatic", ""), ("static", ""), ("automatic", "return;")):
            uncertain = bool(leave)
            for count, second, rules in (
                (ring, "z2 <= s2;", {"s": "Ac_cdc05", "s2": "Ac_cdc01"}),
                (ring, "spread2(s2, t2); z2 <= t2;", {"s": "Ac_cdc05", "s2": "Ac_cdc05"}),
                (wrap, "", {"s": "Ac_cdc07" if uncertain else "Ac_cdc05"}),
            ):
                with self.subTest(lifetime=lifetime, leave=leave, count=count, second=second):
                    rows = self.run_cdc(f"""
task {lifetime} spread(input logic [3:0] x, output logic [3:0] y); y = {{4{{x[0]}}}}; {leave} endtask
task {lifetime} spread2(input logic [3:0] x, output logic [3:0] y); y = {{4{{x[0]}}}}; {leave} endtask
logic [3:0] ptr, s, t, z, s2, t2, z2;
wire [3:0] depth = {{sel, 3'd1}};
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ptr <= 0; else {count}
always_ff @(posedge clk_b) begin s <= ptr; spread(s, t); z <= t; end
{"always_ff @(posedge clk_b) begin s2 <= ptr; " + second + " end" if second else ""}
assign q = ^z, r = ^z2;
""", extended=False)
                    self.assertEqual({row["dest"][4:]: row["rule"] for row in rows}, rules)
                    for row in rows:
                        repeated = row["rule"] != "Ac_cdc01"
                        risk = "CAUTION" if uncertain else "VIOLATION"
                        self.assertEqual(row["category"], risk if repeated else "INFO")
                        self.assertEqual("could not tell" in row["recommendation"], repeated and uncertain)
                        self.assertEqual("wrap" in row["recommendation"], row["rule"] == "Ac_cdc07")

        flops = """
module prim_flop #(parameter bit Spread = 0)(input logic clk, input logic [3:0] d, output logic [3:0] q);
  task automatic spread(input logic [3:0] x, output logic [3:0] y); y = {4{x[0]}}; endtask
  logic [3:0] t;
  if (Spread) always_ff @(posedge clk) begin spread(d, t); q <= t; end else always_ff @(posedge clk) q <= d;
endmodule
module prim_flop_2sync #(parameter bit Spread = 0)(input logic clk, input logic [3:0] d, output logic [3:0] q);
  logic [3:0] s;
  prim_flop first(.clk, .d, .q(s));
  prim_flop #(Spread) second(.clk, .d(s), .q);
endmodule
module prim_lc_sync #(parameter bit Spread = 0)(input logic clk, input logic [3:0] d, output logic [3:0] q);
  prim_flop_2sync #(Spread) sync(.clk, .d, .q);
endmodule
module prim_lc_sender(input logic clk, input logic [3:0] d, output logic [3:0] q);
  prim_flop flop(.clk, .d, .q);
endmodule
"""
        for spread, lifetime, leave, category, sync in (
            (0, "automatic", "", "INFO", "multirail"),
            (1, "automatic", "", "VIOLATION", "two_ff"),
            (1, "static", "", "VIOLATION", "two_ff"),
            (1, "automatic", "return;", "CAUTION", "multirail"),
        ):
            row, = self.run_cdc(f"""
logic [3:0] a, z;
prim_lc_sender sender(.clk(clk_a), .d({{4{{d}}}}), .q(a));
prim_lc_sync #({spread}) receiver(.clk(clk_b), .d(a), .q(z));
assign q = z == 4'b1010;
""", extended=False, extra=flops.replace("task automatic", f"task {lifetime}").replace("endtask", f"{leave} endtask"))
            self.assertEqual((row["category"], row["sync_type"]), (category, sync))
            self.assertEqual("could not tell" in row["recommendation"], bool(leave))

    def test_wide_second_stage_behind_wide_logic(self):
        """The logic of a clear that all the bits share is not searched again for each of them."""
        row, = self.run_cdc("""
logic [511:0] a, s, z, c, k;
always_ff @(posedge clk_a) a <= {a, d};
always_ff @(posedge clk_b) begin s <= a; c <= {c, d}; k <= {k, e}; end
always_ff @(posedge clk_b) if (c != k) z <= '0; else for (int i = 0; i < 512; i++) z[i] <= s[i];
assign q = ^z;
""", extended=False)
        self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc04"))
        self.assertNotIn("could not tell", row["recommendation"])

    def test_first_stage_on_an_output_beyond_the_limits(self):
        """An output that depends on more than its trace follows can show a first stage, too."""
        sources = """
wire [4999:0] w;
assign q = ^w;
for (genvar i = 0; i < 4999; i++) begin : g
    logic x;
    always_ff @(posedge clk_b) x <= e;
    assign w[i] = x;
end
if (1) begin : last assign w[4999] = %s; end
"""
        signals = """
wire [255:0] n[32][13];
wire [31:0] w;
for (genvar k = 0; k < 32; k++) begin : g
    logic [255:0] x;
    always_ff @(posedge clk_b) x <= {x, e};
    assign n[k][0] = x, w[k] = ^n[k][12];
    for (genvar i = 0; i < 12; i++)
        for (genvar j = 0; j < 256; j++) assign n[k][i + 1][j] = n[k][i][j];
end
assign q = ^w, r = %s;
"""
        # A branch that is never taken names the first stage before or after the rest.
        dead = [sources.replace("^w;", q) for q in ("(1'b0 ? s[0] : s[1]) ^ ^w;", "^w ^ (1'b0 ? s[0] : s[1]);")]
        for design, shown, first in ((sources, "m", "m"), (sources, "z", ""), (sources, "s[0]", "s"),
                                     (dead[0], "s[0]", "s"), (dead[1], "s[0]", "s"), (dead[0], "z", ""),
                                     (sources, "s[1]", ""), (sources, "1'b0 ? s[0] : s[1]", ""),
                                     (signals, "m ^ s[0]", "ms"), (signals, "1'b0 ? s[0] : s[1]", "")):
            with self.subTest(design=design, shown=shown):
                rows = self.run_cdc("""
logic a, b, m, z;
logic [1:0] s;
always_ff @(posedge clk_a) begin a <= d; b <= sel; end
always_ff @(posedge clk_b) begin m <= a; z <= m; s <= {s[0], b}; end
""" + design % shown, extended=False)
                self.assertEqual({c["dest"]: c["category"] for c in rows if c["rule"] != "Ac_cdc12"},
                                 {f"top.{stage}": "VIOLATION" if stage in first else "INFO" for stage in "ms"})

    def test_first_stage_clocks_and_drives_no_gate(self):
        """An event, a gate or an inout port reads the stage too, although none is a flop that takes it as data."""
        for read in ("always_ff @(posedge X) r <= d;", "always_ff @(posedge clk_b iff X) r <= d;",
                     "always_ff @(posedge clk_b iff e or posedge X) if (X) r <= 0; else r <= d;",
                     "logic h; always_latch if (!clk_b) h = X; always_ff @(posedge (clk_b & h)) r <= d;",
                     "wire w; nand g(w, X, e); assign r = w;", "assign io = X;", "assign io = e ? X : 1'bz;"):
            for chain, first, last in (("x <= a; y <= x; z <= y; q <= z;", "x", "z"),
                                       ("s <= {s[2:0], a}; q <= s[3];", "s[0]", "s[3]")):
                for bit in (first, last):
                    with self.subTest(read=read, bit=bit):
                        rows = self.run_cdc(f"""
logic a, x, y, z;
logic [3:0] s;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin {chain} end
{read.replace("X", bit)}
""", extended=False)
                        self.assertEqual([(c["category"], c["rule"]) for c in rows if c["source"] == "top.a"],
                                         [("INFO", "Ac_cdc01") if bit == last else ("VIOLATION", "Ac_cdc05")])

    def test_crossing_between_modules_named_like_flop_cells(self):
        body = "always_ff @(posedge clk) q <= d;"
        for name, inside in (("flop", body), ("my_dff", body), ("dffr", body), ("FDRE", body),
                             ("sdff_x1", "if (1) begin : g " + body + " end"), ("dff_wrapper", "inner u(.*);")):
            with self.subTest(name=name):
                rows = self.run_cdc(f"logic a; {name} u_s(clk_a, d, a); {name} u_d(clk_b, a, q);", extra=f"""
module inner(input logic clk, d, output logic q); {body} endmodule
module {name}(input logic clk, d, output logic q); {inside} endmodule
""")
                self.assertEqual([(c["category"], c["rule"], c["source"].split(".")[1], c["dest"].split(".")[1])
                                  for c in rows], [("VIOLATION", "Ac_cdc01", "u_s", "u_d")])

    def test_second_of_three_stages_has_one_reader(self):
        for read in ("always_ff @(posedge y) r <= d;", "assign io = y;", "always_ff @(posedge clk_b) r <= y & d;", ""):
            with self.subTest(read=read):
                rows = self.run_cdc(f"""
logic a, x, y;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin x <= a; y <= x; q <= y; end
{read}
""", "--sync-stages", "3", extended=False)
                self.assertEqual([(c["category"], c["sync_stages"]) for c in rows if c["source"] == "top.a"],
                                 [("VIOLATION", 2) if read else ("INFO", 3)])

    def test_every_captured_bit_goes_through_two_flops(self):
        """The bits of one register can be flops of different stages, or hold, or be written under two names."""
        one = ("VIOLATION", "Ac_cdc01", "none", None)
        tapped = ("VIOLATION", "Ac_cdc05", "two_ff", 2)
        two = ("INFO", "Ac_cdc01", "two_ff", 2)
        for write, use, expected in (
            ("s <= {a, s[0]};", "assign q = s[1];", one),
            ("s[1] <= a; s[0] <= s[0];", "assign q = s[1];", one),
            ("s <= {s[0], a}; s[1] <= a;", "assign q = s[1];", one),
            ("s <= {s[1], a}; q <= s[0];", "", two),
            ("s <= {a, s[0]}; q <= s[1];", "assign r = s[0];", two),
            ("s[0] <= a; s[1] <= s[1]; q <= s[0];", "assign r = s[1];", two),
            ("p <= {p.meta, a}; p.sync <= p.meta;", "assign q = p.sync;", two),
            ("b <= e; p <= {b, a}; if (d) p.sync <= p.meta;", "assign q = p.sync;", one),
            ("m <= a; p <= {d, e}; if (d) p.sync <= m;", "assign q = p.sync;", one),
            ("s <= {a, a}; q <= s[1]; if (s[0]) r <= d;", "", tapped),
            ("s <= {a, a}; q <= s[1]; r <= s[0] & d;", "", tapped),
            ("s <= n; r <= s[0];", "assign n = {s[0], a}; assign q = s[1];", tapped),
            ("n = {s[0], a}; s <= n; r <= s[0];", "assign q = s[1];", tapped),
            ("b <= e; s <= {b, a}; q <= s[sel];", "", one),
            ("b <= e; s <= {b, a}; if (d) q <= s[1]; else q <= s[0];", "", one),
            ("m <= n[sel]; q <= m;", "assign n = {b, a};", ("CAUTION", "Ac_cdc02", "two_ff", 2)),
        ):
            with self.subTest(write=write, use=use):
                row, = (c for c in self.run_cdc(f"""
typedef struct packed {{logic sync, meta;}} pair_t;
logic a, b, m;
logic [1:0] s, n;
pair_t p;
always_ff @(posedge clk_a) a <= d;
always_ff @(posedge clk_b) begin {write} end
{use}
""", extended=False) if c["source"] == "top.a")
                self.assertEqual((row["category"], row["rule"], row["sync_type"], row.get("sync_stages")), expected)

    def test_first_stages_of_a_gray_pointer_have_one_reader(self):
        for read, broken in (("assign r = ^t;", 4), ("always_ff @(posedge clk_b) if (t[0]) r <= d;", 1), ("", 0)):
            with self.subTest(read=read):
                rows = self.run_cdc(f"""
logic [3:0] n, g, t, s;
wire [3:0] next = n + d;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {{n, g}} <= 0; else {{n, g}} <= {{next, next ^ (next >> 1)}};
for (genvar i = 0; i < 4; ++i) sync u(clk_b, g[i], s[i], t[i]);
assign q = ^s;
{read}
""", extended=False, extra="""
module sync(input logic clk, d, output logic q, tap);
always_ff @(posedge clk) {q, tap} <= {tap, d};
endmodule
""")
                self.assertEqual([c["sync_type"] for c in rows], ["gray_code"] * 4)
                self.assertEqual([(c["category"], c["rule"]) for c in rows].count(("VIOLATION", "Ac_cdc05")), broken)
                self.assertEqual(sum(c["category"] == "INFO" for c in rows), 4 - broken)

    def test_assignment_inside_an_expression(self):
        for body, readers in (("q <= (t = a);", "qt"), ("if ((t = a)) q <= d; r <= t;", "qr"),
                              ("case ((t = a)) 1: q <= d; default: q <= e; endcase r <= t;", "qr"),
                              ("q <= d & !(t = a); r <= t;", "qr"), ("t = d; q <= (t ^= a);", "q")):
            with self.subTest(body=body):
                rows = self.run_cdc(f"""
logic a, t;
always_ff @(posedge clk_a) a <= d;
always @(posedge clk_b) begin {body} end
""", extended=False)
                self.assertEqual([(c["dest"], c["category"]) for c in rows],
                                 [(f"top.{reader}", "VIOLATION") for reader in readers])

    def test_targets_in_a_stream_or_a_pattern(self):
        """They are written as in a concatenation, but a stream can give each of them any bit."""
        extra = """
typedef struct packed {logic a, b;} pair_t;
typedef logic row_t [2];
module put(input logic clk, input pair_t d, output pair_t o); always_ff @(posedge clk) o <= d; endmodule
"""
        common = "logic x, y; pair_t v; row_t u; assign u = '{v.a, v.b}; always_ff @(posedge clk_a) v <= {d, e}; "
        reads = "always_ff @(posedge clk_b) begin q <= x; r <= y; end"
        launched, captured = (("x", "q"), ("y", "r")), (("v", "x"), ("v", "y"))
        through = (("v", "q"), ("v", "r"))
        for target, value in (("{x, y}", "v"), ("pair_t'{x, y}", "v"), ("row_t'{x, y}", "u"), ("{<<{x, y}}", "v"),
                              ("{>>{x, y}}", "v"), ("{<<2{x, y}}", "u")):
            for body, rows in (
                    (f"always_ff @(posedge clk_a) {target} <= {value}; {reads}", launched),
                    (f"always_ff @(posedge clk_b) {target} <= {value}; assign {{q, r}} = {{x, y}};", captured),
                    (f"assign {target} = {value}; {reads}", through),
                    (f"always_comb {target} = {value}; {reads}", through),
                    (f"always @(posedge clk_b) begin {target} = {value}; q <= x; r <= y; end", through),
                    (f"put p(clk_a, v, {target if value == 'v' else '{x, y}'}); {reads}", (("p.o", "q"), ("p.o", "r")))):
                with self.subTest(body=body):
                    self.assertEqual([(c["source"], c["dest"], c["category"], c["rule"])
                                      for c in self.run_cdc(common + body, extra=extra, extended=False)],
                                     [(f"top.{source}", f"top.{dest}", "VIOLATION", "Ac_cdc01") for source, dest in rows])
        rows = self.run_cdc("logic a, b, x, y; always_ff @(posedge clk_a) begin a <= d; b <= e; end "
                            "always_ff @(posedge clk_b) {<<{x, y}} <= {a, b}; assign {q, r} = {x, y};", extended=False)
        self.assertEqual({(c["source"], c["dest"]) for c in rows},
                         set(itertools.product(("top.a", "top.b"), ("top.x", "top.y"))))
        # Both stages of a synchronizer are written at once.
        for target, value in (("{x, y}", "{y, v.a}"), ("{x, y}", "pair_t'{b: v.a, a: y}"),
                              ("pair_t'{x, y}", "{y, v.a}"), ("pair_t'{x, y}", "'{b: v.a, a: y}"),
                              ("row_t'{x, y}", "'{y, v.a}"), ("row_t'{x, y}", "'{1: v.a, 0: y}")):
            with self.subTest(target=target, value=value):
                row, = self.run_cdc(f"{common} always_ff @(posedge clk_b) {target} <= {value}; assign q = x;", extra=extra)
                self.assertEqual((row["source"], row["dest"], row["category"], row["sync_stages"]),
                                 ("top.v", "top.y", "INFO", 2))

    def test_names_with_dots(self):
        """The names of a flattened netlist, such as `\\tx.req `, are no paths."""
        extra = """
typedef struct packed {logic lo, hi;} pair_t;
module sync(input logic clk, d, output logic q); logic m; always_ff @(posedge clk) begin m <= d; q <= m; end endmodule
"""
        def rows(body):
            return [(c["source"], c["dest"], c["category"], c["sync_type"]) for c in self.run_cdc(body, extra=extra)]

        def dotted(text, form):
            return re.sub(r"\b([rt]x)_(\w+)", form, text)

        launch = "always_ff @(posedge clk_a) tx_req <= d; "
        for body, source, dest, *kind in (
                (f"logic tx_req; {launch} always_ff @(posedge clk_b) q <= tx_req;", "tx_req", "q", "VIOLATION", "none"),
                (f"logic tx_req; {launch} always_ff @(posedge clk_b) if (tx_req) q <= e;",
                 "tx_req", "q", "VIOLATION", "none"),
                (f"logic tx_req; wire rx_net = tx_req; {launch} always_ff @(posedge clk_b) q <= rx_net;",
                 "tx_req", "q", "VIOLATION", "none"),
                ("logic req; wire rx_net = req; always_ff @(posedge clk_a) req <= d; "
                 "always_ff @(posedge clk_b) q <= rx_net;", "req", "q", "VIOLATION", "none"),
                (f"logic tx_req, rx_meta; {launch} always_ff @(posedge clk_b) begin rx_meta <= tx_req; q <= rx_meta; end",
                 "tx_req", "rx_meta", "INFO", "two_ff"),
                (f"logic tx_req; {launch} sync u(clk_b, tx_req, q);", "tx_req", "u.m", "INFO", "two_ff"),
                ("logic [1:0] tx_bus; always_ff @(posedge clk_a) tx_bus[0] <= d; always_ff @(posedge clk_b) "
                 "begin tx_bus[1] <= e; q <= tx_bus[0]; r <= tx_bus[1]; end", "tx_bus[0]", "q", "VIOLATION", "none"),
                ("pair_t tx_pair; always_ff @(posedge clk_a) tx_pair <= {d, e}; "
                 "always_ff @(posedge clk_b) q <= tx_pair.lo;", "tx_pair", "q", "VIOLATION", "none"),
                (f"if (1) begin : g logic tx_req; {launch} always_ff @(posedge clk_b) q <= tx_req; end",
                 "g.tx_req", "g.q", "VIOLATION", "none")):
            with self.subTest(body=body):
                self.assertEqual(rows(body), [(f"top.{source}", f"top.{dest}", *kind)])
                self.assertEqual(rows(dotted(body, r"\\\1.\2 ")),
                                 [(*(dotted(f"top.{end}", r"\1.\2") for end in (source, dest)), *kind)])

    def test_two_signals_with_one_name(self):
        """A field of `s` and an escaped `\\s.lo `, or a signal and one that the block declares after the read."""
        field = """
typedef struct packed {logic lo, hi;} pair_t; pair_t s; logic \\s.lo ;
always_ff @(posedge CLOCK) s <= {d, e}; always_ff @(posedge OTHER) \\s.lo <= e;
always_ff @(posedge clk_b) begin q <= s.lo; r <= \\s.lo ; end"""
        later = """
logic s; always_ff @(posedge CLOCK) s <= d;
if (1) begin : g always_ff @(posedge clk_b) q <= s; logic s; always_ff @(posedge OTHER) s <= e; end"""
        for body, clock, other, *wanted in ((field, "clk_a", "clk_b", ("top.s", "top.q")),
                                            (field, "clk_b", "clk_a", ("top.s.lo", "top.r")),
                                            (later, "clk_a", "clk_b", ("top.s", "top.g.q")),
                                            (later, "clk_b", "clk_a")):
            with self.subTest(body=body, clock=clock):
                rows = self.run_cdc(body.replace("CLOCK", clock).replace("OTHER", other))
                self.assertEqual([(c["source"], c["dest"]) for c in rows], wanted)

    def test_nested_module_reads_the_module_around_it(self):
        """The rows are those of a nested module that takes the signal through a port."""
        launch = "logic a; always_ff @(posedge clk_a) a <= d; "
        for body, inner, instance, *wanted in (
                (launch, "always_ff @(posedge clk) o <= a;", "", ("a", "i.o", "VIOLATION", "none")),
                (launch, "wire w = ~a; always_ff @(posedge clk) if (w) o <= 1'b1;", "",
                 ("a", "i.o", "VIOLATION", "none")),
                (launch, "always_ff @(posedge clk) o <= a;", "g", ("a", "g.i.o", "VIOLATION", "none")),
                (launch.replace("clk_a", "clk_b"), "always_ff @(posedge clk) o <= a;", ""),
                ("logic s, a; always_ff @(posedge clk_a) s <= d; always_ff @(posedge clk_b) a <= s; ",
                 "always_ff @(posedge clk) o <= a;", "", ("s", "a", "INFO", "two_ff")),
                ("logic s, a, b; always_ff @(posedge clk_a) s <= d; always_ff @(posedge clk_b) begin a <= s; b <= a; end "
                 "assign r = b; ", "always_ff @(posedge clk) if (a) o <= 1'b1;", "", ("s", "a", "VIOLATION", "two_ff"))):
            for port, pin in ((", input logic a", ".a(a), "), ("", "")):
                with self.subTest(body=body, inner=inner, instance=instance, port=port):
                    call = f"inner i({pin}.clk(clk_b), .o(q));"
                    rows = self.run_cdc(f"{body}module inner(input logic clk{port}, output logic o); {inner} endmodule\n"
                                        + (f"if (1) begin : {instance} {call} end" if instance else call))
                    self.assertEqual([(c["source"], c["dest"], c["category"], c["sync_type"]) for c in rows],
                                     [(f"top.{source}", f"top.{dest}", *kind) for source, dest, *kind in wanted])
        # Each instance reads the signal of the instance around it.
        outer = f"""
module outer(input logic clk_a, clk_b, d, output logic q);
  {launch} module inner(input logic clk, output logic o); always_ff @(posedge clk) o <= a; endmodule
  inner i(clk_b, q);
endmodule
"""
        rows = self.run_cdc("outer x(clk_b, clk_b, d, q); outer y(clk_a, clk_b, e, r);", extra=outer)
        self.assertEqual([(c["source"], c["dest"]) for c in rows], [("top.y.a", "top.y.i.o")])

    def test_payload_that_selects_in_a_variable_of_the_block(self):
        """The select of `?:` is data of the capture, in a variable as in a wire. An if or an index is not."""
        qualified = """
logic [7:0] a, m, y; logic va, v1, v2; assign q = ^y;
always_ff @(posedge clk_a) begin if (e) a <= {8{d}}; va <= e; end
always_ff @(posedge clk_b) begin v1 <= va; v2 <= v1; m <= {m, v2}; end
"""
        mux, step = "a[0] ? 8'h1 : 8'h0", "{t[6:0], 1'b0} ^ ((t[7] ^ a[0]) ? 8'h7 : 8'h0)"
        load = "always_ff @(posedge clk_b) if (v2) begin {} end"
        for capture, data in ((load.format(f"y <= {mux};"), True),
                              (f"wire [7:0] t = {mux};" + load.format("y <= t;"), True),
                              ("logic [7:0] t;" + load.format(f"t = {mux}; y <= t;"), True),
                              ("logic [7:0] t;" + load.format(f"t = y; t = {step}; t = {step}; y <= t;"), True),
                              (load.format("y <= 0; if (a[0]) y <= 1;"), False),
                              ("logic [7:0] t;" + load.format("t = 0; if (a[0]) t = 1; y <= t;"), False),
                              ("logic [7:0] t;" + load.format("t = 0; if (a[0]) t = 1; t = ~t; y <= t;"), False),
                              ("logic t;" + load.format("t = m[a[2:0]]; y <= t;"), False)):
            for extended in (False, True):
                with self.subTest(capture=capture, extended=extended):
                    rows = self.run_cdc(qualified + capture, extended=extended)
                    row, = (r for r in rows if (r["source"], r["dest"]) == ("top.a", "top.y"))
                    self.assertEqual((row["category"], row["rule"], row["sync_type"]),
                                     ("CAUTION", "Ac_cdc15", "mux_sync") if data else
                                     ("VIOLATION", "Ac_cdc01", "none"))

    def test_long_chain_of_blocking_steps(self):
        """A block with hundreds of steps on one variable, such as an unrolled CRC, takes a second."""
        steps = "\n".join(f"c = {{c[30:0], 1'b0}} ^ ((c[31] ^ a[{i}]) ? 32'h04C11DB7 : 32'h0);" for i in range(512))
        rows = self.run_cdc(f"""
logic [511:0] a; logic [31:0] c, y; logic va, v1, v2; assign q = ^y;
always_ff @(posedge clk_a) begin if (e) a <= {{512{{d}}}}; va <= e; end
always_ff @(posedge clk_b) begin v1 <= va; v2 <= v1; end
always_ff @(posedge clk_b) if (v2) begin c = y; {steps} y <= c; end
""", extended=False)
        self.assertEqual([(r["source"], r["dest"], r["category"], r["rule"]) for r in rows],
                         [("top.va", "top.v1", "INFO", "Ac_cdc01"), ("top.a", "top.y", "CAUTION", "Ac_cdc15")])

    def test_many_routes_between_two_registers(self):
        """Each of 1200 bits depends on all bits before it: 720,600 routes from one register to the other."""
        steps = "\n".join(f"t = t ^ a[{i}]; y[{i}] <= t;" for i in range(1200))
        row, = self.run_cdc(f"""
logic [1199:0] a, y; logic t; assign q = ^y;
always_ff @(posedge clk_a) a <= {{a, d}};
always_ff @(posedge clk_b) begin t = 0; {steps} end
""", extended=False)
        self.assertEqual((row["source"], row["dest"], row["category"], row["rule"]),
                         ("top.a", "top.y", "VIOLATION", "Ac_cdc01"))

    def test_path_names_what_the_source_passes(self):
        """Not all that the statement reads, or the report grows with the square of the sources of a flop."""
        rows = self.run_cdc("""
logic a, b, c, x, t, y, z; assign q = y, r = z;
always_ff @(posedge clk_a) begin a <= d; b <= e; c <= sel; end
always_ff @(posedge clk_b) x <= d;
wire w = a & b;
always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) y <= 0; else if (c) y <= a ^ w ^ x;
always_ff @(posedge clk_b) begin t = w ^ x; z <= t ^ c; end
""")
        self.assertEqual({(r["source"], r["dest"]): r["path"] for r in rows},
                         {("top.a", "top.y"): ["a", "w"], ("top.b", "top.y"): ["w"], ("top.c", "top.y"): ["c"],
                          ("top.a", "top.z"): ["w"], ("top.b", "top.z"): ["w"], ("top.c", "top.z"): ["c"]})

    def test_with_clause_of_an_array_method(self):
        """The clause reads `a`. Its iterator is no signal, even if a register has the same name."""
        head = ("logic v [4]; always_ff @(posedge clk_b) v <= '{d, e, d, e}; "
                "logic a, x; always_ff @(posedge clk_a) begin a <= d; x <= e; end ")
        for body, *wanted in (
                ("always_ff @(posedge clk_b) q <= v.or() with (item & a);", ("a", "q", "VIOLATION", "none")),
                ("always_ff @(posedge clk_b) q <= v.or(x) with (x & a);", ("a", "q", "VIOLATION", "none")),
                ("always_ff @(posedge clk_b) if (v.and() with (item | a)) q <= e;", ("a", "q", "VIOLATION", "none")),
                ("logic t; always_comb t = v.xor() with (a ? item : 1'b0); always_ff @(posedge clk_b) q <= t;",
                 ("a", "q", "VIOLATION", "none")),
                ("function automatic logic any(); return v.or() with (item & a); endfunction "
                 "always_ff @(posedge clk_b) q <= any();", ("a", "q", "VIOLATION", "none")),
                ("logic m, s; always_ff @(posedge clk_b) begin m <= a; s <= m; q <= s; r <= v.or() with (item & m); end",
                 ("a", "m", "VIOLATION", "three_ff")),
                ("always_ff @(posedge clk_b) q <= v.or() with (item);",)):
            with self.subTest(body=body):
                self.assertEqual([(c["source"], c["dest"], c["category"], c["sync_type"]) for c in self.run_cdc(head + body)],
                                 [(f"top.{source}", f"top.{dest}", *kind) for source, dest, *kind in wanted])

    def test_packed_struct_shift_must_link_each_stage(self):
        for shift, tap, expected in (
                ('{m.mid, m.head, s}', 'head', ('VIOLATION', 'Ac_cdc05', 'two_ff')),
                ('{m.mid, m.head, s}', 'tail', ('INFO', 'Ac_cdc01', 'three_ff')),
                ('{s, m.tail, m.mid}', 'head', ('INFO', 'Ac_cdc01', 'three_ff')),
                ('{m.head, m.mid, s}', 'tail', ('INFO', 'Ac_cdc01', 'two_ff')), # as [2:0] m does: s, head, tail
                ('{m.tail, m.mid, s}', 'tail', ('VIOLATION', 'Ac_cdc01', 'none')),
                ('{m.mid, m.head ^ e, s}', 'tail', ('VIOLATION', 'Ac_cdc01', 'none'))):
            for extended in (False, True):
                with self.subTest(shift=shift, tap=tap, extended=extended):
                    row, = self.run_cdc(f"""
typedef struct packed {{logic tail, mid, head;}} pipe_t;
logic s;
pipe_t m;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) m <= {shift};
assign q = m.{tap};
""", extended=extended)
                    self.assertEqual((row['category'], row['rule'], row['sync_type']), expected)

    def test_packed_struct_shift_in_any_assignment(self):
        for write in ("v <= {%s};", "v = {%s};"):
            for fields, kind in (("l, f", "two_ff"), ("l, m, f", "three_ff"), ("l, m, n, f", "n_ff")):
                names = [f"v.{f}" for f in fields.split(", ")]
                for value, use, *expected in ((names[1:] + ["s"], "v.l", "INFO", kind),
                                              (names[1:] + ["s ^ e"], "v.l", "VIOLATION", "none"),
                                              (names[:-1] + ["s"], "v.l", "VIOLATION", "none")):
                    with self.subTest(write=write, value=value):
                        row, = self.run_cdc(f"""
typedef struct packed {{logic {fields};}} pipe_t;
logic s;
pipe_t v;
always_ff @(posedge clk_a) s <= d;
always @(posedge clk_b) {write % ", ".join(value)}
assign q = {use};
""", extended=False)
                        self.assertEqual([row["category"], row["sync_type"]], expected)

    def test_memory_read_preserves_the_captured_lane(self):
        for source in ("logic [3:0] mem [2];", "logic [1:0][3:0] mem;"):
            for index in ('1', 'sel'):
                for lane in (0, 1):
                    for extended in (False, True):
                        with self.subTest(source=source, index=index, lane=lane, extended=extended):
                            row, = self.run_cdc(f"""
{source}
logic [1:0] first;
always_ff @(posedge clk_a) mem[sel] <= {{e,d,e,d}};
always_ff @(posedge clk_b) begin
  first <= {{mem[{index}][3], 1'b0}};
  q <= first[{lane}];
end
""", extended=extended)
                            if lane:
                                self.assertEqual(row["sync_type"], "two_ff")
                                self.assertNotIn("unresolved bit mapping", row["rationale"])
                            else:
                                self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    def test_same_register_supplies_data_and_async_enable(self):
        for enable in ("s[1]", "sel"):
            for extended in (False, True):
                with self.subTest(enable=enable, extended=extended):
                    row, = self.run_cdc(f"""
logic [1:0] s;
logic first;
always_ff @(posedge clk_a) s <= {{d, e}};
always_ff @(posedge clk_b) begin
  if ({enable}) first <= s[0];
  q <= first;
end
""", extended=extended)
                    if enable == "sel":
                        self.assertEqual(row["sync_type"], "two_ff")
                    else:
                        self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
                        self.assertIn("control", row["rationale"].lower())

    def test_dynamic_memory_write_is_not_a_sync_stage(self):
        for write in ("first <= src; mem[sel] <= first;", "mem[sel] <= src; first <= mem[sel];"):
            for extended in (False, True):
                with self.subTest(write=write, extended=extended):
                    row, = self.run_cdc(f"""
logic src, first;
logic mem [2];
always_ff @(posedge clk_a) src <= d;
always_ff @(posedge clk_b) begin {write} end
assign q = {"mem[0]" if write.startswith("first") else "first"};
""", extended=extended)
                    self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    def test_selector_is_not_a_disjoint_data_bit(self):
        for extended in (False, True):
            row, = self.run_cdc("""
logic s, first;
always_ff @(posedge clk_a) s <= sel;
wire value = s ? d : e;
always_ff @(posedge clk_b) begin first <= value; q <= first; end
""", extended=extended)
            self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
            self.assertNotIn("different bit", row["rationale"])
            self.assertIn("control", row["rationale"].lower())

    def test_second_stage_must_copy_the_crossing_bit(self):
        for extended in (False, True):
            for lane in (0, 1):
                with self.subTest(extended=extended, lane=lane):
                    row, = self.run_cdc(f"""
logic s;
logic [1:0] meta;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    meta <= {{s, 1'b0}};
    q <= meta[{lane}];
end
assign r = meta[1];
""", extended=extended)
                    if lane == 0:
                        self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
                        self.assertIn("bit", row["rationale"])
                    else:
                        self.assertEqual((row["category"], row["rule"]), ("VIOLATION", "Ac_cdc05"))

    def test_first_stage_output_tap_is_bit_specific(self):
        for extended in (False, True):
            for tap in ("meta[1]", "meta[0]", "q", "meta[1] & e"):
                with self.subTest(extended=extended, tap=tap):
                    row, = self.run_cdc(f"""
logic s;
logic [1:0] meta;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    meta <= {{s, 1'b0}};
    q <= meta[1];
end
assign r = {tap};
""", extended=extended)
                    if "meta[1]" in tap:
                        self.assertEqual((row["category"], row["rule"]), ("VIOLATION", "Ac_cdc05"))
                        self.assertIn("top.r", row["rationale"])
                    else:
                        self.assertEqual(row["category"], "INFO")

    def test_duplicate_synchronizers_inside_a_packed_register(self):
        for load, capture, duplicate in (("{s, s}", "meta", True),
                                         ("{2{s}}", "meta", True),
                                         ("{s, s}", "{2{meta[0]}}", False),
                                         ("{s, s}", "{1'b0, meta[0]}", False)):
            with self.subTest(load=load, capture=capture):
                row, = self.run_cdc(f"""
logic s;
logic [1:0] meta, last;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    meta <= {load};
    last <= {capture};
end
assign {{q,r}} = last;
""")
                if duplicate:
                    self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc03"))
                    self.assertIn("duplicate=top.s[0] chains=2", row["rationale"])
                else:
                    self.assertNotIn("duplicate=", row["rationale"])
                    expected = "Ac_cdc05" if capture == "{2{meta[0]}}" else "Ac_cdc01"
                    self.assertEqual(row["rule"], expected)

    def test_split_second_stage_uses_distinct_bits(self):
        for load, other, rule in (("{s,s}", 1, "Ac_cdc03"),
                                  ("{s,s}", 0, "Ac_cdc05"),
                                  ("payload", 1, "Ac_cdc04"),
                                  ("{1'b0,s}", 1, "Ac_cdc01")):
            with self.subTest(load=load, other=other):
                row, = self.run_cdc(f"""
logic s;
logic [1:0] payload, meta;
always_ff @(posedge clk_a) begin s <= d; payload <= {{d,e}}; end
always_ff @(posedge clk_b) begin
    meta <= {load};
    q <= meta[0];
    r <= meta[{other}];
end
""")
                self.assertEqual(row["rule"], rule)

    def test_output_shortens_required_chain(self):
        for tap in ("second", "third"):
            with self.subTest(tap=tap):
                row, = self.run_cdc(f"""
logic s, first, second, third;
always_ff @(posedge clk_a) s <= d;
always_ff @(posedge clk_b) begin
    first <= s;
    second <= first;
    third <= second;
end
assign q = third;
assign r = {tap};
""", "--sync-stages", "3")
                self.assertEqual(row["sync_stages"], 2 if tap == "second" else 3)
                self.assertEqual(row["category"], "VIOLATION" if tap == "second" else "INFO")


if __name__ == "__main__":
    unittest.main()
