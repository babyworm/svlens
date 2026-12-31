"""Check crossings through interfaces, paths, gates, shared nets, and ports or modports that are expressions."""
from itertools import permutations, product
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
COMMON = """
interface bus_if;
  logic valid, ready, clk, rst_n;
  logic [3:0] data;
  struct packed { logic [2:0] id; logic valid; } word;
  modport tx(output valid, data, word, clk, rst_n, input ready);
  modport rx(input valid, data, word, clk, rst_n, output ready);
  modport part(output .valid(data[1]));
  modport parts(input .valid(data[1]), .both(valid & ready), .low(~valid));
endinterface
module flop(input logic clk, d, output logic q); always_ff @(posedge clk) q <= d; endmodule
module sync(input logic clk, d, output logic q); logic m; always_ff @(posedge clk) begin m <= d; q <= m; end endmodule
"""
FF_A, FF_B = "always_ff @(posedge clk_a) ", "always_ff @(posedge clk_b) "
# How a module drives a member of its interface port, and the flop that launches the value.
WRITERS = {"always_ff @(posedge clk) b.valid <= d;": "b.valid",
           "logic r; always_ff @(posedge clk) r <= d; assign b.valid = r;": "u_tx.r",
           "logic r; always_ff @(posedge clk) r <= d; always_comb b.valid = r;": "u_tx.r",
           "flop u(clk, d, b.valid);": "u_tx.u.q"}


class Interfaces(unittest.TestCase):
    def report(self, body, *args, extra="", top="top"):
        """The exit code and the crossings of `top`, which has the interface `b` unless `extra` declares it."""
        rtl = f"""{COMMON}{extra}module top(input logic clk_a, clk_b, rst_n, d, e, output logic q, o);
  bus_if b();
{body}
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            proc = subprocess.run([BINARY, "cdc", "--top", top, "top.sv", "--strict", "--format", "json",
                                   "-o", "out", "-q", *args], cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
        self.assertEqual(proc.returncode, report["summary"]["violations"] + report["summary"]["cautions"])
        return proc.returncode, report["crossings"]

    def rows(self, *args, key=("category", "rule", "sync_stages"), **kwargs):
        return sorted((c["source"].removeprefix("top."), c["dest"].removeprefix("top."), *(c.get(k, 0) for k in key))
                      for c in self.report(*args, **kwargs)[1])

    def test_crossing_without_a_synchronizer(self):
        readers = {"always_ff @(posedge clk) q <= b.valid;": "u_rx.q",
                   "wire v = b.valid; always_ff @(posedge clk) q <= v;": "u_rx.q",
                   "flop u(clk, b.valid, q);": "u_rx.u.q"}
        for port, actual in (("", ""), (".{}", ""), ("", ".{}"), (".{}", ".{}")):
            for write, source in WRITERS.items():
                for read, dest in readers.items():
                    with self.subTest(port=port, actual=actual, write=write, read=read):
                        self.assertEqual(self.rows(
                            f"tx u_tx(clk_a, d, b{actual.format('tx')}); rx u_rx(clk_b, b{actual.format('rx')}, q);",
                            extra=f"module tx(input logic clk, d, bus_if{port.format('tx')} b); {write} endmodule\n"
                                  f"module rx(input logic clk, bus_if{port.format('rx')} b, output logic q); {read} "
                                  "endmodule\n"), [(source, dest, "VIOLATION", "Ac_cdc01", 0)])

    def test_kinds_of_members_and_paths(self):
        ends = """
module tx(input logic clk, d, bus_if.tx b); always_ff @(posedge clk) b.valid <= d; endmodule
module rx(input logic clk, bus_if.rx b, output logic q); always_ff @(posedge clk) q <= b.valid; endmodule
module outer_tx(input logic clk, d, bus_if.tx b); tx u(clk, d, b); endmodule
module outer_rx(input logic clk, bus_if.rx b, output logic q); rx u(clk, b, q); endmodule
module tx_lanes(input logic clk, d, bus_if.tx b[2]);
  for (genvar i = 0; i < 2; i++) begin : g always_ff @(posedge clk) b[i].valid <= d; end
endmodule
module join_buses(bus_if.rx s, bus_if.tx m); assign m.valid = s.valid; endmodule
module tx_part(input logic clk, d, bus_if.part b); always_ff @(posedge clk) b.valid <= d; endmodule
module rx_part(input logic clk, bus_if.parts b, output logic q); always_ff @(posedge clk) q <= b.valid; endmodule
interface reg_if(input logic clk, d); logic r, v; always_ff @(posedge clk) r <= d; assign v = r; endinterface
module variable; logic r; endmodule
"""
        for body, source, dest in (
                (f"{FF_A} b.valid <= d; {FF_B} q <= b.valid;", "b.valid", "q"),
                (f"{FF_A} b.word.valid <= d; {FF_B} q <= b.word.valid;", "b.word.valid", "q"),
                (f"{FF_A} b.data[1:0] <= {{2{{d}}}}; {FF_B} b.data[3:2] <= {{2{{e}}}}; {FF_B} q <= ^b.data;",
                 "b.data[1:0]", "q"),
                ("outer_tx u_tx(clk_a, d, b); outer_rx u_rx(clk_b, b, q);", "b.valid", "u_rx.u.q"),
                ("bus_if c[2](); tx u_tx(clk_a, d, c[1]); rx u_rx(clk_b, c[1], q);", "c[1].valid", "u_rx.q"),
                ("bus_if c[2](); tx_lanes u_tx(clk_a, d, c); rx u_rx(clk_b, c[1], q);", "c[1].valid", "u_rx.q"),
                ("bus_if c(); tx u_tx(clk_a, d, b); join_buses u(b, c); rx u_rx(clk_b, c, q);", "b.valid", "u_rx.q"),
                (f"tx_part u_tx(clk_a, d, b); {FF_B} q <= b.data[1];", "b.part.valid", "q"),
                (f"{FF_A} b.data[1] <= d; rx_part u_rx(clk_b, b, q);", "b.data[1]", "u_rx.q"),
                ("tx_part u_tx(clk_a, d, b); rx_part u_rx(clk_b, b, q);", "b.part.valid", "u_rx.q"),
                (f"reg_if c(clk_a, d); {FF_B} q <= c.r;", "c.r", "q"),
                (f"reg_if c(clk_a, d); {FF_B} q <= c.v;", "c.r", "q"),
                (f"variable u(); {FF_A} u.r <= d; {FF_B} q <= u.r;", "u.r", "q"),
                (f"variable u(); logic a; {FF_A} a <= d; assign u.r = a; {FF_B} q <= u.r;", "a", "q")):
            with self.subTest(body=body):
                self.assertEqual(self.rows(body, extra=ends), [(source, dest, "VIOLATION", "Ac_cdc01", 0)])

    def test_synchronizer(self):
        for write, source in WRITERS.items():
            with self.subTest(write=write):
                self.assertEqual(self.rows(
                    "tx u_tx(clk_a, d, b); rx u_rx(clk_b, b, q);",
                    extra=f"module tx(input logic clk, d, bus_if.tx b); {write} endmodule\n"
                          "module rx(input logic clk, bus_if.rx b, output logic q); sync u(clk, b.valid, q);\n"
                          "endmodule\n"),
                    [(source, "u_rx.u.m", "INFO", "Ac_cdc01", 2)])
        # The stages are members, and another module can read them.
        see = """
module see(input logic clk, e, bus_if.rx b, output logic o); always_ff @(posedge clk) o <= READ & e; endmodule
module pass(input logic clk, d, bus_if.tx b); always_ff @(posedge clk) b.data <= {b.data[2:0], d}; endmodule
"""
        two = f"{FF_B} begin b.data[0] <= a; b.data[1] <= b.data[0]; end assign q = b.data[1]; "
        shift = f"{FF_B} b.data <= {{b.data[2:0], a}}; assign q = b.data[3]; "
        child = "pass u(clk_b, a, b); assign q = b.data[3]; "
        for body, read, dest, *kind in (
                (two, "e", "b.data[0]", "INFO", "Ac_cdc01", 2),
                (two, "b.data[1]", "b.data[0]", "INFO", "Ac_cdc01", 2),
                (two, "b.data[0]", "b.data[0]", "VIOLATION", "Ac_cdc05", 2),
                (shift, "e", "b.data", "INFO", "Ac_cdc01", 4),
                (shift, "b.data[1]", "b.data", "INFO", "Ac_cdc01", 2),
                (child, "e", "b.data", "INFO", "Ac_cdc01", 4)):
            with self.subTest(body=body, read=read):
                self.assertEqual(self.rows(f"logic a; {FF_A} a <= d; {body} see u_see(clk_b, e, b, o);",
                                           extra=see.replace("READ", read)), [("a", dest, *kind)])

    def test_sgdc_input_logic_requires_all_launch_domains(self):
        rtl = """module triad(input logic clk_a, clk_b, clk_c, d, input logic [1:0] e, output logic q);
  logic s;
  always_ff @(posedge clk_c) begin s <= d ^ e[1]; q <= s; end
endmodule
"""
        clocks = "".join(f"clock -name clk_{tag.lower()} -domain D -tag {tag} -period 10\n" for tag in "ABC")
        first = "input -name d -clock clk_a\n"
        both = first + "input -name e -clock clk_b\n"
        for case, declarations, expected, violation in (
                ("same clock", clocks + both.replace("clk_a", "clk_c").replace("clk_b", "clk_c"), ("C", "C"), False),
                ("same domain", clocks + both, ("A", "B"), False),
                ("missing", clocks + first, ("A", ""), True),
                ("async", clocks.replace("clk_b -domain D", "clk_b -domain E") + both, ("A", "B"), True),
                ("skew", clocks.replace("-tag B -period 10", "-tag B -period 13") + both, ("A", "B"), True),
                ("launch exception", clocks + both + "sg_clock_group -group1 A -group2 B\n", ("A", "B"), True)):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as tmp:
                sgdc = Path(tmp, "clocks.sgdc")
                sgdc.write_text(declarations)
                _, rows = self.report("", "--sgdc", str(sgdc), "--extended-checks", extra=rtl, top="triad")
                hazards = [r for r in rows if r["rule"] == "Ac_cdc02"]
                self.assertEqual([r["category"] for r in hazards], ["VIOLATION"] if violation else [])
                chains = {r["source"]: r["source_domain"] for r in rows if r["rule"] == "Port_logic_chain"}
                self.assertEqual(chains, {"triad.d": expected[0], "triad.e[1]": expected[1]})
                for hazard in hazards:
                    self.assertEqual(hazard["source_domain"], chains[hazard["source"]])
                    self.assertCountEqual(hazard["path"], chains)

    def test_ports_of_the_top(self):
        # Both ports of the top have the path `bus_if`.
        extra = """
module ends(input logic clk_a, clk_b, d, bus_if.tx t, bus_if.rx r, output logic q);
  always_ff @(posedge clk_a) t.valid <= d; always_ff @(posedge clk_b) q <= READ;
endmodule
"""
        for read, *rows in (("r.valid",), ("t.valid", ("bus_if.valid", "ends.q", "VIOLATION", "Ac_cdc01", 0))):
            with self.subTest(read=read):
                self.assertEqual(self.rows("", "--allow-toplevel-iface-ports", extra=extra.replace("READ", read),
                                           top="ends"), rows)

    def test_logic_around_the_first_stage(self):
        parts = """
module rx(input logic clk, e, bus_if.parts b, output logic q);
  logic m; always_ff @(posedge clk) begin m <= READ; q <= m; end
endmodule
"""
        for read, sources, *kind in (("b.valid", ["b.data[1]"], "INFO", "Ac_cdc01", 2),
                                     ("b.low", ["b.valid"], "CAUTION", "Ac_cdc02", 2),
                                     ("b.both", ["b.ready", "b.valid"], "CAUTION", "Ac_cdc02", 2)):
            with self.subTest(read=read):
                self.assertEqual(self.rows(f"{FF_A} begin b.valid <= d; b.ready <= e; b.data[1] <= d; end "
                                           "rx u_rx(clk_b, e, b, q);", extra=parts.replace("READ", read)),
                                 [(source, "u_rx.m", *kind) for source in sources])

    def test_modport_that_is_a_mux(self):
        # As a net with the same value: the data goes through logic, and the select picks it.
        logic, pick = ("CAUTION", "Ac_cdc02", 2), ("VIOLATION", "Ac_cdc01", 0)
        for value, read, *rows in (("p.s ? p.a : p.b", "w", ("a", *logic), ("b", *logic), ("s", *pick)),
                                   ("{p.s ? p.a : 1'b0, p.b}", "w[1]", ("a", *logic), ("s", *pick)),
                                   ("{p.s ? p.a : 1'b0, p.b}", "w[0]", ("b", "INFO", "Ac_cdc01", 2)),
                                   ("p.v[p.s]", "w", ("s", *pick), ("v", *logic)),
                                   ("p.m[p.s]", "w", ("m", *logic), ("s", *pick))):
            extra = f"""
interface mux_if; logic a, b, s; logic [1:0] v; logic m[2];
  modport see(input .w({value.replace("p.", "")}));
endinterface
module rx(input logic clk, mux_if.see p, output logic q); logic m, t; USE endmodule
"""
            for use in (f"{{}} begin m <= p.{read}; q <= m; end", f"wire n = p.{read}; {{}} begin m <= n; q <= m; end",
                        f"{{}} begin t = p.{read}; m <= t; q <= m; end"):
                with self.subTest(value=value, use=use):
                    self.assertEqual(self.rows(f"mux_if p(); {FF_A} begin p.a <= d; p.b <= e; p.s <= e; p.v <= {{d, e}}; "
                                               "p.m[0] <= d; p.m[1] <= e; end rx u(clk_b, p, q);",
                                               extra=extra.replace("USE", use.format("always_ff @(posedge clk)"))),
                                     [(f"p.{source}", "u.m", *kind) for source, *kind in rows])

    def test_modport_that_joins_signals(self):
        # An output that is a concatenation has no net of its own: a write sets the signals, each at its bits.
        extra = """
interface join_if; logic a, b; logic [2:0] v;
  modport tx(output .w({a, v[2:1], b})); modport rx(input .w({b, v[2:1], a}));
endinterface
module two(input logic clk, input logic [1:0] d, output logic [1:0] q); always_ff @(posedge clk) q <= d; endmodule
module put(input logic clk, d, e, join_if.tx p); logic [1:0] hi, lo; WRITE endmodule
module see(input logic clk, join_if.rx p, output logic q); always_ff @(posedge clk) q <= p.w[BIT]; endmodule
"""
        flops = "always_ff @(posedge clk) begin hi <= {d, e}; lo <= {e, d}; end "
        whole, halves = ("p.tx.w",) * 4, ("u.hi", "u.hi", "u.lo", "u.lo")
        for write, sources in (
                ("always_ff @(posedge clk) p.w <= {d, e, d, e};", whole),
                ("always_ff @(posedge clk) begin p.w[3] <= d; p.w[2:0] <= {e, d, e}; end", whole),
                ("always_ff @(posedge clk) for (int i = 0; i < 4; i++) p.w[i] <= d ^ i[0];", whole),
                ("for (genvar i = 0; i < 4; i++) always_ff @(posedge clk) p.w[i] <= d;",
                 [f"p.tx.w[{i}]" for i in (3, 2, 1, 0)]),
                (flops + "assign p.w = {hi, lo};", halves),
                (flops + "assign {p.w[2:0], p.w[3]} = {hi[0], lo, hi[1]};", halves),
                (flops + "always_comb begin p.w[3:2] = hi; p.w[1:0] = lo; end", halves),
                ("two x(clk, {d, e}, p.w[3:2]); two y(clk, {e, d}, p.w[1:0]);", ("u.x.q",) * 2 + ("u.y.q",) * 2)):
            for i, name in enumerate(("a", "v[2]", "v[1]", "b")):
                for read, dest in ((f"{FF_B} q <= p.{name};", "q"), ("see x(clk_b, p, q);", "x.q")):
                    with self.subTest(write=write, name=name, read=read):
                        self.assertEqual(self.rows(f"join_if p(); put u(clk_a, d, e, p); {read}",
                                                   extra=extra.replace("WRITE", write).replace("BIT", "0213"[i])),
                                         [(sources[i], dest, "VIOLATION", "Ac_cdc01", 0)])
            # No modport names v[0].
            self.assertEqual(self.rows(f"join_if p(); put u(clk_a, d, e, p); {FF_B} q <= p.v[0];",
                                       extra=extra.replace("WRITE", write).replace("BIT", "0")), [])

    def test_modport_that_is_logic(self):
        # Its signals are read where the modport is: after a blocking write, or in another module than their stages.
        extra = """
interface pipe_if;
  logic v, en, last; logic [2:0] w; logic s[3];
  modport own(output v, input .gated(v & en));
  modport tap(input .word(w[0] & en), .word_end(~w[2]), .stage(s[0] & en), .stage_end(~s[2]));
endinterface
module put(input logic clk, d, pipe_if.own p); always @(posedge clk) begin p.v = d; p.v = p.gated; end endmodule
module see(input logic clk, pipe_if.tap p, output logic o); always_ff @(posedge clk) o <= p.READ; endmodule
"""
        word = f"{FF_B} p.w <= {{p.w[1:0], a}}; assign q = p.w[2];"
        flops = f"{FF_B} begin p.s[0] <= a; p.s[1] <= p.s[0]; p.s[2] <= p.s[1]; end assign q = p.s[2];"
        put = "put u_put(clk_b, a, p); assign q = p.v;"
        for body, read, dest, *kind in ((put, "word", "p.v", "VIOLATION", "Ac_cdc01", 0),
                                        (word, "word_end", "p.w", "INFO", "Ac_cdc01", 3),
                                        (word, "word", "p.w", "VIOLATION", "Ac_cdc05", 2),
                                        (flops, "stage_end", "p.s", "INFO", "Ac_cdc01", 3),
                                        (flops, "stage", "p.s", "VIOLATION", "Ac_cdc01", 0)):
            with self.subTest(body=body, read=read):
                self.assertEqual(self.rows(f"pipe_if p(); logic a; assign p.en = e; {FF_A} a <= d; {body} "
                                           "see u_see(clk_b, p, o);", extra=extra.replace("READ", read)),
                                 [("a", dest, *kind)])

    def test_port_that_is_an_expression(self):
        # The same flop with a plain port and with ports that name parts of its own signals.
        flops = ("input logic d, output logic q); always_ff @(posedge clk) q <= d;",
                 "input .d(i), output logic q); logic i; always_ff @(posedge clk) q <= i;",
                 "input logic d, output .q(r)); logic r; always_ff @(posedge clk) r <= d;",
                 "input .d(v[0]), output .q(v[1])); logic [1:0] v; always_ff @(posedge clk) v[1] <= v[0];")
        for form, ports in enumerate(flops):
            name = ("q", "q", "r", "v[1]")[form]
            extra = f"module cell_ff(input logic clk, {ports} endmodule\n"
            for body, *rows in (
                    ("cell_ff x(.clk(clk_b), .d(a), .q(m)), y(.clk(clk_b), .d(m), .q(q));",
                     ("a", "INFO", "Ac_cdc01", 2)),
                    ("cell_ff x(.clk(clk_b), .d(~a), .q(m)), y(.clk(clk_b), .d(m), .q(q));",
                     ("a", "CAUTION", "Ac_cdc02", 2)),
                    ("cell_ff x(.clk(clk_b), .d(a & c), .q(m)), y(.clk(clk_b), .d(m), .q(q));",
                     ("a", "CAUTION", "Ac_cdc02", 2), ("c", "CAUTION", "Ac_cdc02", 2)),
                    ("cell_ff x(.clk(clk_b), .d(a), .q(m)), y(.clk(clk_b), .d(m & e), .q(q));",
                     ("a", "VIOLATION", "Ac_cdc01", 0)),
                    ("cell_ff x(.clk(clk_b), .d(a), .q(m)), y(.clk(clk_b), .d(m), .q(q)), "
                     "z(.clk(clk_b), .d(m & e), .q(o));",
                     ("a", "VIOLATION", "Ac_cdc05", 2))):
                with self.subTest(ports=ports, body=body):
                    self.assertEqual(self.rows(f"logic a, c, m; {FF_A} begin a <= d; c <= e; end {body}", extra=extra),
                                     [(source, f"x.{name}", *kind) for source, *kind in rows])

    def test_ports_that_join_signals(self):
        extra = """
module pair_out(input logic clk, d, e, output .w({s, t}));
  logic s, t; always_ff @(posedge clk) begin s <= d; t <= e; end
endmodule
module pair_in(input logic clk, input .w({s, t}), output logic q, o);
  logic s, t; always_ff @(posedge clk) begin q <= s; o <= t; end
endmodule
"""
        for body, *wanted in (
                (f"pair_out u(clk_a, d, e, w); {FF_B} q <= w[1];", ("u.s", "q")),
                (f"pair_out u(clk_a, d, e, w); {FF_B} q <= w[0];", ("u.t", "q")),
                (f"{FF_A} w <= {{d, e}}; pair_in u(clk_b, w, q, o);", ("w", "u.o"), ("w", "u.q")),
                (f"logic a; {FF_A} a <= d; pair_in u(clk_b, {{e, a}}, q, o);", ("a", "u.o"))):
            with self.subTest(body=body):
                self.assertEqual(self.rows("logic [1:0] w; " + body, extra=extra),
                                 [(*pair, "VIOLATION", "Ac_cdc01", 0) for pair in wanted])

    def test_ports_that_name_parts_of_a_vector(self):
        # A port outside an ANSI list has both its part and the whole vector in slang.
        extra = """
module get(clk, HEAD, q, o); input clk; DIR [1:0] v; output q, o; reg q, o;
  always @(posedge clk) begin q <= v[1]; o <= v[0]; end
endmodule
module put(clk, d, e, HEAD); input clk, d, e; output [1:0] v; reg [1:0] v;
  always @(posedge clk) v[1] <= d; always @(posedge clk) v[0] <= e;
endmodule
module twice(clk, HEAD, q); input clk; DIR [1:0] v; output q; reg m, q;
  always @(posedge clk) begin m <= v[1]; q <= m; end
endmodule
module joined(clk, .w({v[1], k, v[0]}), q); input clk, k; input [1:0] v; output [1:0] q; reg [1:0] q;
  always @(posedge clk) q <= v;
endmodule
"""
        launch = f"logic a, c, f; {FF_A} begin a <= d; c <= e; f <= d ^ e; end wire wa = a, wc = c;"
        violation, pins = ("VIOLATION", "Ac_cdc01", 0), ".clk(clk_b), .q(q)"
        for head in (".x(v[1]), .y(v[0])", ".y(v[0]), .x(v[1])"):
            for direction in ("input", "inout"):
                for body, *rows in (
                        (f"{launch} get u({pins}, .o(o), .x(wa), .y(wc));",
                         ("a", "u.q", *violation), ("c", "u.o", *violation)),
                        (f"{launch} get u({pins}, .o(o), .x(wa));", ("a", "u.q", *violation)),
                        (f"{launch} get u({pins}, .o(o), .y(wa));", ("a", "u.o", *violation)),
                        (f"{launch} twice u({pins}, .x(wa), .y(wc));", ("a", "u.m", "INFO", "Ac_cdc01", 2)),
                        (f"{launch} joined u(clk_b, {{a, c, f}}, {{q, o}});",
                         ("a", "u.q", *violation), ("f", "u.q", *violation)),
                        (f"wire wa, wc; put u(.clk(clk_a), .d(d), .e(e), .x(wa), .y(wc)); {FF_B} {{q, o}} <= {{wa, wc}};",
                         ("u.v[0]", "o", *violation), ("u.v[1]", "q", *violation))):
                    with self.subTest(head=head, direction=direction, body=body):
                        self.assertEqual(self.rows(body, extra=extra.replace("HEAD", head).replace("DIR", direction)),
                                         rows)

    def test_output_of_the_top_that_names_signals(self):
        """It reads exactly the bits that it names, and the first stage must not be one of them."""
        clear, tapped = ("INFO", "Ac_cdc01"), ("VIOLATION", "Ac_cdc05")
        for names, declared, expected in (("{s, q}", "s, q", tapped), ("{t, q}", "t, q", clear),
                                          ("{q, w}", "q, w", tapped), ("v[0]", "[2:0] v", tapped),
                                          ("v[1]", "[2:0] v", clear), ("{v[2], v[1]}", "[2:0] v", clear),
                                          ("{v[0], v[1]}", "[2:0] v", tapped)):
            for header in (f"input logic clk_a, clk_b, d, output .y({names}));",
                           f"clk_a, clk_b, d, .y({names})); input clk_a, clk_b, d; output {declared};"):
                with self.subTest(header=header):
                    stages = "v <= {v[1:0], a};" if "v" in names else "s <= a; t <= s; q <= t;"
                    row, = self.report("", top="m", extra=f"""
module m({header}
  logic a, s, t, q; logic [2:0] v; wire w = s;
  always @(posedge clk_a) a <= d;
  always @(posedge clk_b) begin {stages} end
endmodule
""")[1]
                    self.assertEqual((row["category"], row["rule"]), expected)

    def test_gate_switch_or_alias(self):
        # Each drives w from the flop a. The nets of a switch or an alias drive each other, which counts as logic.
        extra = "primitive both(output y, input i, j); table 1 1 : 1; 0 ? : 0; ? 0 : 0; endtable endprimitive\n"
        for wiring, logic in (("assign w = a;", False), ("buf g(w, a);", False), ("not g(w, a);", True),
                              ("and g(w, e, a);", True), ("bufif1 g(w, a, e);", True), ("nmos g(w, a, e);", True),
                              ("both g(w, a, e);", True), ("wire v = a; tran g(v, w);", True),
                              ("wire v = a; tran g(w, v);", True), ("wire v = a; alias v = w;", True),
                              ("wire v = a; wire u; alias w = u = v;", True)):
            body = f"logic a, s; {FF_A} a <= d; wire w; {wiring} {FF_B}"
            with self.subTest(wiring=wiring):
                self.assertEqual(self.rows(body + "q <= w;", extra=extra), [("a", "q", "VIOLATION", "Ac_cdc01", 0)])
                self.assertEqual(self.rows(body + "begin s <= w; q <= s; end", extra=extra),
                                 [("a", "s", *(("CAUTION", "Ac_cdc02", 2) if logic else ("INFO", "Ac_cdc01", 2)))])

    def test_input_net_with_a_driver_of_its_own(self):
        # It is still the net of the parent, whatever is joined to it inside or drives one of its bits.
        for wiring in ("alias l = i[0];", "tran g(l, i[0]);", "tran g(i[0], l);", "tranif1 g(l, i[0], i[0]);",
                       "assign i[0] = 1'bz;", "keep k(i[0]);"):
            for read, source in (("i[0]", "a"), ("i[1]", "c"), ("l", "a")):
                if read == "l" and "l" not in wiring:
                    continue
                with self.subTest(wiring=wiring, read=read):
                    self.assertEqual(self.rows(f"logic a, c; {FF_A} begin a <= d; c <= e; end rx u(clk_b, {{c, a}}, q);",
                                               extra=f"""
module keep(inout wire w); assign w = 1'bz; endmodule
module rx(input logic clk, input wire [1:0] i, output logic q); wire l; {wiring} flop u(clk, {read}, q); endmodule
"""), [(source, "u.u.q", "VIOLATION", "Ac_cdc01", 0)])

    def test_net_shared_through_inout_ports(self):
        extra = """
module pad(inout wire w, input logic clk, d, output logic q);
  logic a; always_ff @(posedge clk) begin a <= d; q <= w; end
  assign w = q ? a : 1'bz;
endmodule
module deep(inout wire w, input logic clk, d, output logic q); pad u(w, clk, d, q); endmodule
module look(inout wire w, input logic clk, output logic q); sync u(clk, w, q); endmodule
module pass(input wire w, input logic clk, output logic q); look u(w, clk, q); endmodule
module idle(inout wire w); endmodule
module chip(inout wire w, input logic clk_a, clk_b, d, e, output logic q, o);
  pad u(w, clk_a, d, q), v(w, clk_b, e, o);
endmodule
"""
        def both(u, v):
            return sorted((f"{x}.{reg}", f"{y}.q", "VIOLATION", "Ac_cdc01", 0)
                          for x, y in ((u, v), (v, u)) for reg in "aq")
        launch = f"logic a; {FF_A} a <= d; "
        for body, rows in (
                ("wire w; pad u(w, clk_a, d, q), v(w, clk_b, e, o);", both("u", "v")),
                ("wire w; deep u(w, clk_a, d, q); deep v(w, clk_b, e, o);", both("u.u", "v.u")),
                ("wire [1:0] w; pad u(w[1], clk_a, d, q); deep v(w[1], clk_b, e, o);", both("u", "v.u")),
                ("wire [1:0] w; pad u(w[1], clk_a, d, q), v(w[0], clk_b, e, o);", []),
                ("wire v, w; alias v = w; pad x(v, clk_a, d, q), y(w, clk_b, e, o);", both("x", "y")),
                (launch + "wire w; assign w = a; look u(w, clk_b, q);", [("a", "u.u.m", "INFO", "Ac_cdc01", 2)]),
                (launch + "pass u(a, clk_b, q);", [("a", "u.u.u.m", "INFO", "Ac_cdc01", 2)]),
                (launch + f"wire w; assign w = a; idle u(w); {FF_B} q <= w;",
                 [("a", "q", "VIOLATION", "Ac_cdc01", 0)])):
            with self.subTest(body=body):
                self.assertEqual(self.rows(body, extra=extra), rows)
        self.assertEqual(self.rows("", extra=extra, top="chip"),
                         [(f"chip.{s}", f"chip.{t}", *kind) for s, t, *kind in both("u", "v")])

    def test_long_chain_of_inout_ports(self):
        # Its nets all drive each other, so each receiver sees both drivers, wherever they are.
        extra = "module link(inout wire x, y); tran t(x, y); endmodule\n"
        for hops in (3, 300, 1500):
            with self.subTest(hops=hops):
                rows = self.rows(f"""
logic a, c; {FF_A} begin a <= d; c <= e; end
wire [{hops}:0] w; assign w[0] = e ? a : 1'bz; assign w[{hops}] = d ? c : 1'bz;
for (genvar i = 0; i < {hops}; i++) begin : g link u(w[i], w[i + 1]); end
sync x(clk_b, w[0], q), y(clk_b, w[{hops // 2}], o), z(clk_b, w[{hops}]);
""", extra=extra, key=("category", "rule"))
                self.assertEqual(rows, [(s, f"{r}.m", "CAUTION", "Ac_cdc02") for s in "ac" for r in "xyz"])

    def test_long_chain_of_nets(self):
        # More of them than a trace of single bits follows.
        self.assertEqual(self.rows(f"""
logic a, m; {FF_A} a <= d; wire [11500:0] w; assign w[0] = a;
for (genvar i = 0; i < 11500; i++) begin : g
  wire r, s, t, u, v, x, y, z; assign r = w[i], s = r, t = s, u = t, v = u, x = v, y = x, z = y, w[i + 1] = z;
end
{FF_B} begin m <= w[11500]; q <= m; end
"""), [("a", "m", "INFO", "Ac_cdc01", 2)])

    def test_port_of_a_child_in_a_generate_scope(self):
        """The scope writes one bit of the register that its child reads, and another scope writes the other bit."""
        for actual, crosses in (("w[0]", True), ("w[1]", False), ("^w", True)):
            for scopes in ("if (1) begin : g0 {} end if (1) begin : g1 {} end", "{} if (1) begin : g1 {} end"):
                with self.subTest(actual=actual, scopes=scopes):
                    rows = self.rows("logic [1:0] w;" + scopes.format(
                        FF_A + "w[0] <= d;", FF_B + f"w[1] <= e; flop u(clk_b, {actual}, q);"))
                    self.assertEqual([r[1:] for r in rows], [("g1.u.q", "VIOLATION", "Ac_cdc01", 0)] * crosses)

    def test_iff_condition(self):
        # It enables the registers of its block, as an if around the statements does.
        launch = f"logic a, m, s; {FF_A} a <= d; "
        synced = launch + f"{FF_B} begin m <= a; s <= m; end "
        for body, *rows in ((launch + "always_ff @(posedge clk_b iff a) q <= d;", ("a", "q", "VIOLATION", "Ac_cdc01", 0)),
                            (launch + "always_ff @(posedge clk_b iff a & e or negedge rst_n) "
                             "if (!rst_n) q <= 1'b0; else if (e) q <= d;", ("a", "q", "VIOLATION", "Ac_cdc01", 0)),
                            (synced + "always_ff @(posedge clk_b iff s) q <= d;", ("a", "m", "INFO", "Ac_cdc01", 2))):
            with self.subTest(body=body):
                self.assertEqual(self.rows(body), rows)

    def test_temporary_of_a_block(self):
        # The modports list b.ready, which is no read of it.
        self.assertEqual(self.rows(f"logic a, m; {FF_A} a <= d; "
                                   "always @(posedge clk_b) begin b.ready = a; m <= b.ready; q <= m; end"),
                         [("a", "m", "INFO", "Ac_cdc01", 2)])

    def test_gray_code(self):
        for code, *kind in (("n ^ (n >> 1)", "INFO", "Ac_cdc01", 2), ("n", "CAUTION", "Ac_cdc04", 2)):
            with self.subTest(code=code):
                self.assertEqual(self.rows(f"""
logic [3:0] c, n, m, s; assign n = c + 1'b1; assign q = s[3];
always_ff @(posedge clk_a or negedge rst_n)
  if (!rst_n) begin c <= '0; b.data <= '0; end else begin c <= n; b.data <= {code}; end
{FF_B} begin m <= b.data; s <= m; end"""), [("b.data", "m", *kind)])

    def test_reset_and_clock(self):
        # X is a signal of the top, then a member, and then a member that a child reads.
        clear = "always_ff @(posedge clk_b or negedge X) if (!X) q <= 1'b0; else q <= d;"
        for member, write, read, *kinds in (
                ("rst_n", "always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) X <= 1'b0; else X <= 1'b1;",
                 clear, ("INFO", "Ac_cdc12", 0), ("VIOLATION", "Ac_cdc06", 0)),
                ("rst_n", "logic m; always_ff @(posedge clk_b or negedge rst_n) "
                 "if (!rst_n) begin m <= 1'b0; X <= 1'b0; end else begin m <= 1'b1; X <= m; end",
                 clear, ("INFO", "Reset_release", 2)),
                ("clk", "assign X = clk_a;", "always_ff @(posedge clk_b) q <= X;", ("CAUTION", "Ac_cdc09", 0))):
            path = "b." + member
            child = f"module rx(input logic clk_b, d, bus_if.rx b, output logic q); {read} endmodule\n"
            for name, reader, dest in (("x", read, "q"), (path, read, "q"), (path, "rx u_rx(.*);", "u_rx.q")):
                with self.subTest(write=write, name=name, reader=reader):
                    self.assertEqual(self.rows(f"logic x; {write} {reader}".replace("X", name), "--extended-checks",
                                               extra=child.replace("X", path)),
                                     [(name, dest, *kind) for kind in kinds])

    def test_clock_and_reset_ports_with_another_name_inside(self):
        # The rows are those of the module whose ports are its own signals.
        flop = "always_ff @(posedge CK or negedge RN) if (!RN) q <= 1'b0; else q <= d; endmodule\n"
        plain = "module rx(input logic ck, rn, d, output logic q); " + flop.replace("CK", "ck").replace("RN", "rn")
        forms = [(head + flop).replace("RN", "n").replace("CK", clock) for head, clock in (
            ("module rx(input .ck(k), input .rn(n), input logic d, output logic q); logic k, n; ", "k"),
            ("module rx(.ck(k), .rn(n), .d(d), .q(q)); input logic k, n, d; output logic q; ", "k"),
            ("module rx(input .ck(w[0]), input .rn(n), input logic d, output logic q); logic n; logic [1:0] w; ", "w[0]"),
            ("module rx(.ck(w[0]), .rn(n), .d(d), .q(q)); input logic [1:0] w; input logic n, d; output logic q; ",
             "w[0]"))]
        source = "module source(input logic clk, output .ck(w)); wire w; assign w = clk; endmodule\n"
        pins = ".d(d), .q(q));"
        for body, *wanted in (
                (f"logic r; {FF_A} r <= rst_n; rx u(.ck(clk_b), .rn(r), {pins}", ("r", "u.q", "VIOLATION", "Ac_cdc06", 0)),
                (f"logic r; {FF_A} r <= rst_n; rx u(.ck(clk_b), .rn(~r), {pins}",
                 ("r", "u.q", "VIOLATION", "Ac_cdc06", 0)),
                (f"logic r; {FF_B} r <= rst_n; rx u(.ck(clk_b), .rn(r), {pins}",),
                ("logic m, r; always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) {r, m} <= '0; "
                 f"else {{r, m}} <= {{m, 1'b1}}; rx u(.ck(clk_b), .rn(r), {pins}",),
                (f"logic a; {FF_A} a <= e; rx u(.ck(clk_a), .rn(rst_n), .d(a), .q(q));",),
                (f"logic a; {FF_A} a <= e; wire k; source s(clk_a, k); rx u(.ck(k), .rn(rst_n), .d(a), .q(q));",),
                (f"logic a; {FF_A} a <= e; wire k; source s(clk_b, k); rx u(.ck(k), .rn(rst_n), .d(a), .q(q));",
                 ("a", "u.q", "VIOLATION", "Ac_cdc01", 0)),
                (f"logic a, m; {FF_A} a <= e; rx u(.ck(clk_b), .rn(rst_n), .d(a), .q(m)), "
                 "v(.ck(clk_b), .rn(rst_n), .d(m), .q(q));", ("a", "u.q", "INFO", "Ac_cdc01", 2))):
            with self.subTest(body=body):
                self.assertEqual(self.rows(body, extra=source + plain), wanted)
            extended = self.rows(body, "--extended-checks", extra=source + plain)
            for form in forms:
                with self.subTest(body=body, form=form):
                    self.assertEqual(self.rows(body, extra=source + form), wanted)
                    self.assertEqual([row for row in self.rows(body, "--extended-checks", extra=source + form)
                                      if row[3] != "Clock_driver"], extended) # an INFO on a clock that is a bit

    @staticmethod
    def getters(kind, form):
        """An instance `kind` with three flop stages, a toggle and functions that return them, written as `form`."""
        functions = " ".join(f"function automatic logic {name}(); {form.format(value, name=name)} endfunction"
                             for name, value in (("f", "a"), ("s", "s0"), ("t", "s1 ^ s2"), ("nested", "f()")))
        return f"""{kind} source(input logic ca, cb, d, e);
  logic a, s0, s1, s2, hold;
  always_ff @(posedge ca) begin a <= d; hold <= e; end
  always_ff @(posedge cb) begin s0 <= a; s1 <= s0; s2 <= s1; end
  {functions}
end{kind}
"""

    def test_a_function_that_returns_a_signal_is_that_signal(self):
        """Each use of `F`, `S` and `T` gives the same rows for a call of the getter as for the signal."""
        uses = {
            "data": FF_B + "q <= F;",
            "synchronizer": "logic m; " + FF_B + "begin m <= F; q <= m; end",
            "second_stage": FF_B + "q <= S;",
            "condition": FF_B + "if (F) q <= e;",
            "wire": "wire w = F; " + FF_B + "q <= w;",
            "port": "sync u(clk_b, F, q);",
            "gated_load": FF_B + "if (T) q <= i.hold;",
            "clock": "always_ff @(posedge F) q <= e;",
            "clock_port": "flop u(F, e, q);",
            "clock_wire": "wire c = F; always_ff @(posedge c) q <= e;",
            "clock_mux": "wire c = F ? clk_a : clk_b; always_ff @(posedge c) q <= e;",
            "reset": "wire n = F; logic m; always_ff @(posedge clk_b or negedge n) "
                     "if (!n) begin m <= 0; q <= 0; end else begin m <= 1; q <= m; end",
            "raw_reset": "wire n = F; always_ff @(posedge clk_b or negedge n) if (!n) q <= 0; else q <= e;",
        }
        for kind, form in product(("interface", "module"),
                                  ("return {};", "{name} = {};", "begin return {}; end")):
            for use, text in uses.items():
                with self.subTest(kind=kind, form=form, use=use):
                    direct, *called = (
                        self.rows("source i(clk_a, clk_b, d, e); " + text.replace("F", first)
                                  .replace("S;", stage + ";").replace("T)", toggle + ")"),
                                  "--extended-checks", extra=self.getters(kind, form))
                        for first, stage, toggle in (("i.a", "i.s0", "i.s1 ^ i.s2"), ("i.f()", "i.s()", "i.t()"),
                                                     ("i.nested()", "i.s()", "i.t()")))
                    self.assertTrue(direct)
                    self.assertEqual(called, [direct, direct])

    def test_a_function_reads_the_signal_of_its_own_instance(self):
        """Neither another instance on another clock nor a signal of the caller has a part in it."""
        extra = """interface source(input logic clk, d);
  logic a;
  always_ff @(posedge clk) a <= d;
  function automatic logic get(); return a; endfunction
  function automatic logic any(); return a | d; endfunction
endinterface
"""
        for call in ("get", "any"):
            for body, expected in (
                (f"source i[1:0](.clk({{clk_a, clk_b}}), .d(d)); {FF_B} q <= i[0].{call}(); {FF_B} o <= i[1].{call}();",
                 [("i[1].a", "o")]),
                (f"source x(clk_a, d); source y(clk_b, d); {FF_B} q <= y.{call}(); {FF_B} o <= x.{call}();",
                 [("x.a", "o")]),
                (f"source x(clk_b, d); logic a; {FF_A} a <= d; {FF_B} q <= x.{call}();", []),
                (f"source x(clk_a, d); logic a; {FF_B} a <= d; {FF_B} q <= x.{call}();", [("x.a", "q")]),
            ):
                with self.subTest(call=call, body=body):
                    self.assertEqual([row[:2] for row in self.rows(body, extra=extra) if row[2] == "VIOLATION"
                                      or row[3] == "Setup_task"], expected)

    def test_a_getter_gives_the_rows_of_what_it_returns(self):
        """Also as a clock with logic, a reset and a clock port, and for a clock that is sampled as data."""
        reset = "always_ff @(posedge clk_b or negedge r) if (!r) {q, o} <= '0; else {q, o} <= {o, 1'b1};"
        for value, body in (
            ("ca & en", "always_ff @(posedge x.VALUE) o <= d; always_ff @(posedge y.VALUE) q <= o;"),
            ("ca & en", ("wire ca = clk_a, en = e; always_ff @(posedge (ca & en)) o <= d; "
                         "always_ff @(posedge y.VALUE) q <= o;")),
            ("ca", f"{FF_B} q <= x.VALUE;"),
            ("!a", "wire r = x.VALUE; " + reset),
            ("v[1]", reset.replace("!r)", "!x.VALUE)").replace("negedge r", "negedge x.VALUE")),
            ("cks[1]", f"{FF_B} o <= d; child u(x.VALUE, o, q);"),
            ("cks[0]", f"{FF_B} o <= d; child u(x.VALUE, o, q);"),
        ):
            extra = f"""interface source(input logic ca, cb, en, d);
  logic a; logic [1:0] v; wire [1:0] cks = {{cb, ca}};
  always_ff @(posedge ca) begin a <= d; v <= {{d, a}}; end
  function automatic logic get(); return {value}; endfunction
endinterface
module child(input logic clk, d, output logic q); always_ff @(posedge clk) q <= d; endmodule
"""

            rows = []
            for direct in (False, True):
                text = body
                for name in "xy":
                    path = re.sub(r"(?<![\w'.])(cks|ca|en|a|v)\b", rf"{name}.\1", value)
                    text = text.replace(f"{name}.VALUE", f"({path})" if direct else f"{name}.get()")
                text = "source x(clk_a, clk_b, e, d); source y(clk_b, clk_a, e, d); " + text
                rows.append([row for row in self.rows(text, extra=extra) if "(" not in row[0]])  # not named clocks
            with self.subTest(value=value, body=body):
                self.assertEqual(*rows)
                self.assertEqual(bool(rows[0]), value != "cks[1]")

    def test_clock_logic_of_two_modports(self):
        """Each has the clock of its own interface."""
        extra = """interface clocks(input logic ck, en); modport rx(input .c(ck & en)); endinterface
module both(clocks.rx x, y, input logic d, output logic q);
  logic a; always_ff @(posedge x.c) a <= d; always_ff @(posedge y.c) q <= a;
endmodule
"""
        for instances, expected in (("clocks x(clk_a, e); clocks y(clk_b, e); both u(x, y, d, q);",
                                     [("u.a", "u.q", "VIOLATION")]),
                                    ("clocks x(clk_a, e); both u(x, x, d, q);", [])):
            with self.subTest(instances=instances):
                self.assertEqual([row[:3] for row in self.rows(instances, extra=extra) if "(" not in row[0]], expected)

    def test_clocking_blocks_with_clock_logic_of_two_interfaces(self):
        extra = "interface clocks(input logic ck, en); clocking cb @(posedge (ck & en)); endclocking endinterface\n"
        body = "clocks x(clk_a, e); clocks y(clk_b, e); logic a; always_ff @(x.cb) a <= d; always_ff @(y.cb) q <= a;"
        self.assertIn(("a", "q", "VIOLATION"), [row[:3] for row in self.rows(body, extra=extra)])

    def test_a_getter_of_a_reset(self):
        """A reset synchronizer releases through its two flops, also if a function returns the reset."""
        for value, active in (("r", "!"), ("!r", "")):
            extra = f"""interface resets(input logic clk, d);
  logic r; always_ff @(posedge clk) r <= d;
  function automatic logic get(); return {value}; endfunction
endinterface
"""
            body = f"""resets x(clk_a, d); logic m;
always_ff @(posedge clk_b or {'negedge' if active else 'posedge'} x.get())
  if ({active}x.get()) {{q, m}} <= 0; else {{q, m}} <= {{m, 1'b1}};"""
            with self.subTest(value=value):
                self.assertEqual([row for row in self.rows(body, "--extended-checks", extra=extra)
                                  if row[2] == "VIOLATION"], [])

    def test_a_getter_of_a_signal_named_like_the_reset(self):
        """The flop of the interface is no reset of the module, so its use as an enable is a crossing."""
        extra = """interface source(input logic clk, d);
  logic rst_n; always_ff @(posedge clk) rst_n <= d;
  function automatic logic ok(); return rst_n; endfunction
endinterface
"""
        for condition in ("x.rst_n", "x.ok()", "x.ok() && rst_n"):
            with self.subTest(condition=condition):
                self.assertIn(("x.rst_n", "q", "VIOLATION"), [row[:3] for row in self.rows(
                    "source x(clk_a, d); always_ff @(posedge clk_b or negedge rst_n) "
                    f"if (!rst_n) q <= 0; else if ({condition}) q <= ~q;", extra=extra)])

    def test_a_getter_beside_the_reset_of_the_same_name(self):
        """The reset gives the rows that it gives beside a signal of another name."""
        first = "if (!rst_n) q <= 0; else "
        for load in (first + "q <= x.ok();", first + "if (x.ok() && rst_n) q <= e;",
                     "begin automatic logic go; go = x.ok(); if (!rst_n) q <= 0; else if (go) q <= e; end"):
            rows = []
            for name in ("rst_n", "other"):
                extra = f"""interface source(input logic clk, d);
  logic {name}; always_ff @(posedge clk) {name} <= d;
  function automatic logic ok(); return {name}; endfunction
endinterface
module part(input logic clk, d, e, rst_l, output logic q);
  logic r, rst_n; always_ff @(posedge clk or negedge rst_l) if (!rst_l) {{rst_n, r}} <= 0; else {{rst_n, r}} <= {{r, 1'b1}};
  source x(clk, d); always_ff @(posedge clk or negedge rst_n) {load}
endmodule
"""
                rows.append(self.rows("part u(clk_b, d, e, rst_n, q);", "--extended-checks", extra=extra))
            with self.subTest(load=load):
                self.assertEqual(*([(row[0].replace("x.rst_n", "x.other"), *row[1:]) for row in part] for part in rows))

    def test_a_raw_reset_beside_a_settled_enable_of_the_same_name(self):
        extra = """interface source(input logic clk, d);
  logic s, rst_n; always_ff @(posedge clk) begin s <= d; rst_n <= s; end
  function automatic logic up(); return rst_n; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  logic a, f; logic [1:0] rst_n; always_ff @(posedge clk_a) begin rst_n <= {d, e}; a <= d; end
  source x(clk_b, a); always_ff @(posedge clk_b) f <= ~f;
  always_ff @(posedge clk_b or negedge rst_n[1]) if (!rst_n[1]) q <= 0; else if (x.up()) q <= x.up() ^ f;
endmodule
"""
        self.assertIn(("u.rst_n", "u.q", "VIOLATION"),
                      [row[:3] for row in self.rows("part u(clk_a, clk_b, d, e, q);", extra=extra)])

    def test_getters_of_two_instances_before_the_first_stage(self):
        extra = """interface link(input logic clk, d);
  logic req; always_ff @(posedge clk) req <= d;
  function automatic logic get(); return req; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  logic m, sel_a, sel_m, sel; link a(clk_a, d); link b(clk_a, e);
  always_ff @(posedge clk_a) sel_a <= d;
  always_ff @(posedge clk_b) begin sel_m <= sel_a; sel <= sel_m; end
  always_ff @(posedge clk_b) begin LOAD q <= m; end
endmodule
"""
        for load in ("if (sel) m <= a.get(); else m <= b.get();", "m <= a.get(); if (sel) m <= b.get();",
                     "case (sel) 1: m <= a.get(); default: m <= b.get(); endcase"):
            rows = [sorted(row[:3] for row in self.rows("part u(clk_a, clk_b, d, e, q);",
                                                        extra=extra.replace("LOAD", text)))
                    for text in (load, load.replace("get()", "req"))]
            with self.subTest(load=load):
                self.assertEqual(*rows)
                self.assertIn(("u.a.req", "u.m", "VIOLATION"), rows[0])

    def test_a_signal_read_by_its_path_and_through_its_getter(self):
        extra = """interface link(input logic clk, d);
  logic req; struct packed {logic o, en;} st; always_ff @(posedge clk) begin req <= d; st.en <= d; end
  function automatic logic get(); return req; endfunction
  function automatic logic field(); return st.en; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  logic m, s; link a(clk_a, d); link b(clk_a, e);
  always_ff @(posedge clk_b) begin s <= ~s; LOAD q <= m; end
endmodule
"""
        for load, direct in (("if (s) m <= a.req; else m <= ~a.get();", "if (s) m <= a.req; else m <= ~a.req;"),
                             ("m <= a.get() & a.req;", "m <= a.req & a.req;"),
                             ("m <= a.st.en ^ a.field();", "m <= a.st.en ^ a.st.en;"),
                             ("if (s) m <= b.get(); else m <= a.get() & a.req;",
                              "if (s) m <= b.req; else m <= a.req & a.req;")):
            with self.subTest(load=load):
                self.assertEqual(*[sorted(row[:3] for row in self.rows("part u(clk_a, clk_b, d, e, q);",
                                                                       extra=extra.replace("LOAD", text)))
                                   for text in (load, direct)])

    def test_a_field_named_like_its_struct_is_another_input(self):
        extra = """interface link(input logic clk, d, e);
  struct packed {logic en; struct packed {logic en;} st;} st; logic [1:0] req;
  always_ff @(posedge clk) begin st.en <= d; st.st.en <= e; req[0] <= d; req[1] <= e; end
  function automatic logic en(); return st.en; endfunction
  function automatic logic low(); return req[0]; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  logic m, s; link a(clk_a, d, e); struct packed {logic en; struct packed {logic en;} st;} st;
  struct packed {logic valid, data;} data;
  always_ff @(posedge clk_a) begin st.en <= d; st.st.en <= e; data.valid <= d; data.data <= e; end
  always_ff @(posedge clk_b) begin s <= ~s; if (s) m <= ONE; else m <= OTHER; q <= m; end
endmodule
"""
        for one, other in (("st.st.en", "st.en"), ("data.data", "data[1]"), ("a.en()", "a.st.st.en"),
                           ("a.low()", "a.req[1]")):
            for pair in ((one, other), (other, one)):
                rows = self.rows("part u(clk_a, clk_b, d, e, q);",
                                 extra=extra.replace("ONE", pair[0]).replace("OTHER", pair[1]))
                with self.subTest(pair=pair):
                    self.assertEqual({row[2] for row in rows if row[1] == "u.m"}, {"VIOLATION"})

    def test_a_path_that_stands_for_two_fields_is_not_the_getter_of_one(self):
        extra = """interface link(input logic clk, d, e);
  struct packed {logic o, en;} ar[2]; always_ff @(posedge clk) begin ar[0].en <= d; ar[0].o <= e; ar[1] <= {d, e}; end
  function automatic logic get(); return ar[0].en; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  logic m, s, t; link a(clk_a, d, e);
  always_ff @(posedge clk_b) begin s <= ~s; t <= t ^ s; LOAD q <= m; end
endmodule
"""
        reads = ("a.ar[0].en", "a.ar[0].o", "a.get()")
        for x, y, z in permutations(reads):
            load = f"if (s) m <= {x}; else if (t) m <= {y}; else m <= {z};"
            rows = self.rows("part u(clk_a, clk_b, d, e, q);", extra=extra.replace("LOAD", load))
            with self.subTest(load=load):
                self.assertEqual({row[2] for row in rows if row[1] == "u.m"}, {"VIOLATION"})
        rows = self.rows("part u(clk_a, clk_b, d, e, q);",
                         extra=extra.replace("LOAD", "if (t) m <= a.ar[s].en; else m <= a.get();"))
        self.assertEqual({row[2] for row in rows if row[1] == "u.m"}, {"VIOLATION"})

    def test_a_modport_port_that_stands_for_two_signals_is_not_the_getter_of_one(self):
        extra = """interface link(input logic clk, d, e);
  logic req, vld; always_ff @(posedge clk) begin req <= d; vld <= e; end
  function automatic logic get(); return req; endfunction
  modport rx(input .req(PORT), import get);
endinterface
module stage(input logic clk_b, link.rx p, output logic q);
  logic m, s; always_ff @(posedge clk_b) begin s <= ~s; if (s) m <= ONE; else m <= OTHER; q <= m; end
endmodule
module part(input logic clk_a, clk_b, d, e, output logic q); link i(clk_a, d, e); stage v(clk_b, i, q); endmodule
"""
        for port, pair in product(("{req, vld}", "{vld, req}"), permutations(("p.req", "p.get()"))):
            if port == "{vld, req}":  # the port gives its bit 0
                pair = [read.replace("p.req", "p.req[1]") for read in pair]
            text = extra.replace("PORT", port).replace("ONE", pair[0]).replace("OTHER", pair[1])
            with self.subTest(port=port, pair=pair):
                rows = self.rows("part u(clk_a, clk_b, d, e, q);", extra=text)
                self.assertEqual({row[2] for row in rows if row[1] == "u.v.m"}, {"VIOLATION"})

    def test_a_getter_of_a_signal_named_like_the_flop(self):
        extra = """interface link(input logic clk, d);
  logic NAME; always_ff @(posedge clk) NAME <= d;
  function automatic logic get(); return NAME; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  logic m; link a(clk_a, d); always_ff @(posedge clk_b) begin m <= a.get(); q <= m; end
endmodule
"""
        rows = [[row[1:] for row in self.rows("part u(clk_a, clk_b, d, e, q);", extra=extra.replace("NAME", name))]
                for name in ("m", "other")]
        self.assertEqual(*rows)

    def test_a_getter_of_a_signal_named_like_a_struct_or_an_escaped_one(self):
        """The struct `st` and its field are one input."""
        for names, load in ((("st", "other"), "m <= x.get() ^ st.en;"),
                            (("\\st.en ", "\\s.other "), "if (s) m <= x.get(); else m <= st.en;"),
                            (("\\st.en ", "\\s.other "), "if (s) m <= x.get(); else m <= \\st.en ;")):
            rows = []
            for name in names:
                declaration = "logic \\st.en ;" if "\\" in load else "struct {logic o, en;} st;"
                target = "\\st.en " if "\\" in load else "st.en"
                extra = f"""interface link(input logic clk, d);
  logic {name}; always_ff @(posedge clk) {name} <= d;
  function automatic logic get(); return {name}; endfunction
endinterface
module part(input logic clk_a, clk_b, d, e, output logic q);
  {declaration} logic m, s; link x(clk_a, d); always_ff @(posedge clk_a) {target} <= e;
  always_ff @(posedge clk_b) begin s <= ~s; {load} q <= m; end
endmodule
"""
                rows.append(sorted(row[1:] for row in self.rows("part u(clk_a, clk_b, d, e, q);", extra=extra)))
            with self.subTest(load=load):
                self.assertEqual(*rows)

    def test_a_getter_that_ends_nowhere(self):
        """Functions that call each other name no signal, and a gate still needs a settled one."""
        for body, dest in (("function automatic logic f(); return g(); endfunction "
                            "function automatic logic g(); return logic'(f()); endfunction "
                            "logic h; " + FF_A + "h <= d; " + FF_B + "if (f()) q <= h;", "q"),
                           ("logic h, s; " + FF_A + "h <= d; " + FF_B + "s <= h; "
                            "function automatic logic f(); return s; endfunction " + FF_B + "if (f()) q <= h;", "q")):
            with self.subTest(body=body):
                self.assertIn(("h", dest, "VIOLATION"), [row[:3] for row in self.rows(body)])

    def test_generated_clock(self):
        launch = "module tx(input logic d, bus_if.rx b, output logic a); always_ff @(posedge b.clk) a <= d; endmodule\n"
        for drive in ("assign b.clk = clk_a;", f"initial b.clk = 1'b0; {FF_A} b.clk <= ~b.clk;"):
            with self.subTest(drive=drive):
                self.assertEqual(self.rows(f"logic a; {drive} tx u_tx(d, b, a); {FF_B} q <= a;", extra=launch),
                                 [("u_tx.a", "q", "VIOLATION", "Ac_cdc01", 0)])

    def test_clock_gate(self):
        gate = """
module gate(bus_if.rx b, output logic gclk);
  logic en; always_latch if (PHASEb.clk) en = b.valid; assign gclk = b.clk & en;
endmodule
"""
        body = f"logic a; assign b.clk = clk_a; assign b.valid = e; gate u(b, c.clk); {FF_A} a <= d; "
        for phase, kind in (("!", ("INFO", "gated")), ("", ("VIOLATION", "asynchronous"))):
            with self.subTest(phase=phase):
                self.assertEqual(self.rows("bus_if c(); " + body + "always_ff @(posedge c.clk) q <= a;",
                                           extra=gate.replace("PHASE", phase), key=("category", "relationship")),
                                 [("a", "q", *kind)])

    def test_clock_and_reset_that_a_modport_computes(self):
        # A receiver behind the modport gives the rows of the one that uses the signals of the interface.
        extra = """
interface sys_if(input logic clk, en, rst_n, input logic [1:0] v);
  logic l; always_latch if (!clk) l = en;
  wire gate = clk & en, safe = clk & l;
  clocking cb @(posedge clk); endclocking
  modport rx(input .ck(CLOCK), .clr(~rst_n), clocking cb);
endinterface
module rx(sys_if.rx s, input logic a, b, input logic [3:0] w, output logic [1:0] q, output logic [3:0] x);
  logic m, n;
  always_ff @(EVENT) if (s.clr) begin q <= '0; m <= '0; n <= '0; end else begin q <= {a, b}; m <= a; n <= m; end
  always_ff @(EVENT) if (s.clr) x <= '0; else if (n) x <= w;
endmodule
"""
        plain = extra.replace("sys_if.rx s", "sys_if s").replace("s.clr", "!s.rst_n")

        def rows(rtl, event):
            found = self.rows(f"""
logic a, c; logic [3:0] w, x; logic [1:0] y; assign q = ^{{x, y}};
always_ff @(posedge clk_a) begin a <= d; if (!a) w <= {{4{{d}}}}; end {FF_B} c <= e;
sys_if s(clk_b, e, rst_n, {{clk_b, clk_a}}); rx u(s, a, c, w, y, x);""", extra=rtl.replace("EVENT", event))
            # A gate in the modport has no net, so it has another name.
            return sorted(("gate" if source in ("s.gate", "s.(clk&en)") else source, *row) for source, *row in found)

        for clock, same in (("clk", "posedge s.clk"), ("~clk", "negedge s.clk"), ("clk ^ 1'b1", "negedge s.clk"),
                            ("v[1]", "posedge s.v[1]"), ("clk & en", "posedge s.gate"), ("clk & l", "posedge s.safe"),
                            ("cb", "posedge s.clk")):
            with self.subTest(clock=clock):
                wanted = rows(plain.replace("CLOCK", "clk"), same + " or negedge s.rst_n")
                self.assertIn(("a", "u.m", "INFO", "Ac_cdc01", 2), wanted)
                event = "s.cb" if clock == "cb" else "posedge s.ck"
                self.assertEqual(rows(extra.replace("CLOCK", clock.replace("cb", "clk")), event + " or posedge s.clr"),
                                 wanted)

    def test_hint_lists_no_reset(self):
        for member, listed in (("rst_n", "(top.b.valid)"), ("ready", "(top.b.ready, top.b.valid)")):
            with self.subTest(member=member):
                _, (row,) = self.report(f"""
logic [3:0] r; assign b.{member} = rst_n; assign b.valid = e; assign q = ^r; {FF_A} b.data <= {{4{{d}}}};
always_ff @(posedge clk_b or negedge b.{member}) if (!b.{member}) r <= '0; else if (b.valid) r <= b.data;""")
                self.assertIn(f"[Ac_cdc08] Conditional wide-bus capture {listed}", row["recommendation"])


if __name__ == "__main__":
    unittest.main()
