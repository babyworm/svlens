"""Check post-synchronizer bit paths and pre-synchronizer logic via the CDC CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Reconvergence(unittest.TestCase):
    def run_cdc(self, body, *args, extended=True, extra="", sgdc=""):
        rtl = extra + """
module top(input logic clk_a, clk_b, clk_c, rst_n, d, e, sel, output logic q, r);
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
            proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True)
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
logic s,m,n,t;
always_ff @(posedge clk_a) begin s<=d; t<=e; end
always_ff @(posedge clk_b) begin m<=s; n<=m; end
always_ff @(posedge clk_c) if(n) q<=t;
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
            case = f"""
logic src, valid, v1, v2, v3, w1, w2, w3, tick, mixed;
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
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
                             ("wire x = sel ? tick : other;", False)):
            case = f"""
logic src, valid, v1, v2, tick, other, mixed;
{driver}
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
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

    def test_mux_enable_respects_counted_stages(self):
        for tail, enough in (("v3<=v2;", True), ("if(sel) v3<=v2;", False),
                             ("v3<=v2; r<=v2;", False)):
            case = f"""
logic src, valid, v1, v2, v3;
always_ff @(posedge clk_a) begin src<=d; valid<=e; end
always_ff @(posedge clk_b) begin
    v1<=valid; v2<=v1;
    {tail}
    if(v3) q<=src;
end
"""
            for extended in (False, True):
                with self.subTest(tail=tail, extended=extended):
                    rows = self.run_cdc(case, "--sync-stages", "3", extended=extended)
                    valid, = (c for c in rows if c["dest"] == "top.v1")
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
        for packed in ("[3:0]", "[0:3]", "[7:4]", "[4:7]"):
            low = min(int(packed[1]), int(packed[3]))
            for extended in (False, True):
                with self.subTest(packed=packed, extended=extended):
                    rows = self.run_cdc(f"""
logic a,b;
always_ff @(posedge clk_a) begin a<=d; b<=e; end
wire {packed} bus;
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
            # Preserve conservative reads for other layouts and expressions.
            ("choose ? p : other", "low", {"choose", "a", "b", "c", "f"}),
            ("choose ? {b,a} : g", "low", {"choose", "a", "b", "c", "f"}),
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

    def test_packed_struct_shift_must_link_each_stage(self):
        for shift, tap, expected in (
                ('{m.mid, m.head, s}', 'head', ('VIOLATION', 'Ac_cdc05', 'two_ff')),
                ('{m.mid, m.head, s}', 'tail', ('INFO', 'Ac_cdc01', 'three_ff')),
                ('{s, m.tail, m.mid}', 'head', ('INFO', 'Ac_cdc01', 'three_ff')),
                ('{m.head, m.mid, s}', 'tail', ('VIOLATION', 'Ac_cdc01', 'none')),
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
