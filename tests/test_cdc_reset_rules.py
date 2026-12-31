"""Exercise reset paths at the opt-in CDC CLI boundary."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
SGDC = ("clock -name clk_a -period 10 -domain D -tag A\n"
        "clock -name clk_b -period 10 -domain D -tag B\n")
ASYNC = SGDC + "sg_clock_group -asynchronous -group1 A -group2 B\n"
RESET = ASYNC + "reset -name rst_a_n -value 0 -async\n"


def ff(name, value, reset: str | None = "rst_a_n", clock="clk_a", high=False, init="0"):
    if not reset:
        return f"always_ff @(posedge {clock}) {name} <= {value};\n"
    edge, test = ("posedge", "") if high else ("negedge", "!")
    return (f"always_ff @(posedge {clock} or {edge} {reset}) "
            f"if ({test}{reset}) {name} <= {init}; else {name} <= {value};\n")


def chain(tag="s", reset="rst_a_n"):
    return (f"logic rst_{tag}1, rst_{tag}2;\n" + ff(f"rst_{tag}1", "1'b1", reset)
            + ff(f"rst_{tag}2", f"rst_{tag}1", reset))


class ResetRules(unittest.TestCase):
    def run_case(self, body, *args, prefix="", sgdc=None, extended=True):
        rtl = prefix + """
module top(input logic clk_a, clk_b, rst_a_n, rst_b_n, d, e, sel, output logic q, r);
""" + body + "\nendmodule\n"
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            if sgdc is not None:
                Path(tmp, "clocks.sgdc").write_text(sgdc)
                args = (*args, "--sgdc", "clocks.sgdc")
            if extended:
                args = (*args, "--extended-checks")
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--format", "json", "-o", "out", "-q", *args],
                                  cwd=tmp, text=True, capture_output=True, check=False)
            self.assertGreaterEqual(proc.returncode, 0, proc.stderr)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode, report["summary"]["violations"] + report["summary"]["cautions"])
            if extended:
                self.assertEqual(sum(row["edges"] for row in report["structural"]["rdc_matrix"]),
                                 sum(row["rule"] == "Rdc_crossing" for row in report["crossings"]))
            return report["crossings"]

    def findings(self, rule, *args, **kwargs):
        return [c for c in self.run_case(*args, **kwargs) if c["rule"] == rule]

    def test_single_bit_reset_slice_across_port(self):
        sink = """
module sink(input logic clk, rst_n, d, output logic q);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 0; else q <= d;
endmodule
"""
        source = "logic generated_n; wire [1:0] clocks = {clk_b, clk_a};" + ff("generated_n", "d", None)

        def check(bus, reset, extended=True, clock="clocks[1:1]"):
            body = source + f"wire {bus} pins = {{rst_a_n, generated_n}}; sink u({clock}, {reset}, e, q);"
            rows = self.run_case(body, prefix=sink, extended=extended)
            return [(c["rule"], c["source"], c["dest"], c["category"]) for c in rows
                    if c["category"] in ("VIOLATION", "CAUTION")]

        for bus, bit, neighbor in (("[3:2]", 2, 3), ("[2:3]", 3, 2)):
            for select in (f"[{bit}]", f"[{bit}:{bit}]", f"[{bit} +: 1]", f"[{bit} -: 1]"):
                with self.subTest(bus=bus, select=select):
                    for extended in (False, True):
                        self.assertEqual(check(bus, "pins" + select, extended),
                                         [("Ac_cdc06", "top.generated_n", "top.u.q", "VIOLATION")])
            self.assertEqual(check(bus, f"pins[{neighbor}:{neighbor}]"), [])

        self.assertEqual(check("[3:2]", "pins[2:2]", clock="clocks[0:0]"),
                         [("Reset_release", "top.generated_n", "top.u.q", "CAUTION")])
        for reset in ("pins[2 + sel +: 1]", "pins[4:4]", "pins[3:2]", "sel ? pins[2:2] : pins[3:3]"):
            with self.subTest(reset=reset):
                self.assertEqual(check("[3:2]", reset), [("Reset_logic", "top.u.rst_n", "top.u.q", "CAUTION")])

    def test_unnamed_foreign_reset_only_on_the_flop_it_resets(self):
        source = "logic event_n;" + ff("event_n", "d", None)
        for edge, guard in (("negedge", "!event_n"), ("posedge", "event_n")):
            with self.subTest(edge=edge):
                rows = self.run_case(source + f"""
always_ff @(posedge clk_b or {edge} event_n)
  if ({guard}) q <= 0; else begin q <= ~q; r <= e; end
""")
                self.assertEqual([(c["source"], c["dest"], c["category"]) for c in rows
                                  if c["rule"] == "Ac_cdc06"], [("top.event_n", "top.q", "VIOLATION")])
                self.assertFalse(any(c["rule"] == "Reset_release" and c["dest"] == "top.q" for c in rows))

    def test_unnamed_control_needs_an_unambiguous_async_constant_load(self):
        source = "logic event_n;" + ff("event_n", "d", None)
        target = ff("q", "e", "event_n", "clk_b")
        for before, after in ((" or negedge event_n", ""), ("!event_n", "!event_n && sel"),
                              ("negedge", "posedge"), ("q <= 0", "q <= d"),
                              ("q <= 0", "if (sel) q <= 0"), ("q <= e", "q <= event_n"),
                              ("negedge event_n", "negedge event_n or posedge sel")):
            with self.subTest(after=after):
                rows = self.run_case(source + target.replace(before, after))
                self.assertFalse(any(c["rule"] == "Ac_cdc06" for c in rows))

    def test_release_chain_does_not_depend_on_reset_name(self):
        for name in ("rst_gen_q", "event_n"):
            for high in (False, True):
                for extended in (False, True):
                    with self.subTest(name=name, high=high, extended=extended):
                        body = (f"logic {name}, s, t;" + ff(name, "d", None)
                                + ff("s", str(int(not high)), name, "clk_b", high, str(int(high)))
                                + ff("t", "s", name, "clk_b", high, str(int(high)))
                                + ff("q", "~q", "t", "clk_b", high))
                        rows = self.run_case(body, extended=extended)
                        self.assertFalse([c for c in rows if c["category"] in ("VIOLATION", "CAUTION")])

    def test_release_chain_of_each_lane(self):
        """A stage that is a bit of a vector or of an array, or a field of a row, is a flop like a scalar one."""
        stages = "if (!rst_c_n) begin S1 <= 0; S2 <= 0; end else begin S1 <= 1; S2 <= S1; end"
        use = "always_ff @(posedge clk_b or negedge S2) if (!S2) o[i] <= 0; else o[i] <= e;"
        good = {"correct": (stages, use),
                "joined": ("if (!rst_c_n) {S2, S1} <= 2'b00; else {S2, S1} <= {S1, 1'b1};", use)}
        bad = {"alone": (stages.replace("S2 <= S1", "S2 <= 1"), use),
               "same value": (stages.replace("S1 <= 1", "S1 <= 0"), use),
               "enabled": (stages.replace("S2 <= S1", "if (sel) S2 <= S1"), use),
               "tapped": (stages, use.replace("<= e", "<= e ^ S1")),
               "one lane": (stages.replace("S2 <= S1", "S2 <= ZERO"), use)}
        for s1, s2, declaration in (("s1", "s2", ""), ("s1[i]", "s2[i]", "logic [1:0] s1, s2;"),
                                    ("s1[i]", "s2[i]", "logic s1 [2], s2 [2];"),
                                    ("s[i].a", "s[i].b", "struct packed {logic a, b;} s [2];"),
                                    ("s.a[i]", "s.b[i]", "struct packed {logic [1:0] a, b;} s;")):
            for case, (block, uses) in {**good, **bad}.items():
                if case == "one lane" and not declaration:
                    continue
                lane = f"always_ff @(posedge clk_b or negedge rst_c_n) {block} {uses}"
                for name, value in (("S1", s1), ("S2", s2), ("ZERO", s1.replace("[i]", "[0]"))):
                    lane = lane.replace(name, value)
                with self.subTest(stage=s1, declaration=declaration, case=case):
                    rows = self.run_case("logic rst_c_n;" + ff("rst_c_n", "d") + "logic [1:0] o; assign q = ^o;" + declaration
                                         + "for (genvar i = 0; i < 2; i++) begin : g "
                                         + ("" if declaration else "logic s1, s2;") + lane + " end", extended=False)
                    self.assertEqual({(c["category"], c["rule"]) for c in rows},
                                     set() if case in good else {("VIOLATION", "Ac_cdc06")})

    def test_unnamed_release_chain_does_not_cover_bypasses(self):
        source = "logic event_n, s, t;" + ff("event_n", "d", None)
        stages = (ff("s", "1", "event_n", "clk_b") + "wire a = ~event_n;"
                  + ff("t", "s", "a", "clk_b", high=True))
        bypass = ff("q", "~q", "event_n", "clk_b") + ff("r", "event_n", None, "clk_b")
        for extended in (False, True):
            rows = self.run_case(source + stages + bypass, extended=extended)
            self.assertCountEqual([(c["dest"], c["rule"]) for c in rows if c["category"] == "VIOLATION"],
                                  [("top.q", "Ac_cdc06"), ("top.r", "Ac_cdc01")])

    def test_release_chain_keeps_short_data_chain_and_raw_consumer(self):
        body = ("logic event_n, s, t, data_a, m;" + ff("event_n", "d", None)
                + ff("s", "1", "event_n", "clk_b") + ff("t", "s", "event_n", "clk_b")
                + ff("data_a", "e", None) + ff("m", "data_a", None, "clk_b")
                + ff("q", "m", None, "clk_b") + ff("r", "event_n", None, "clk_b"))
        for extended in (False, True):
            rows = self.run_case(body, "--sync-stages", "3", extended=extended)
            hits = [c for c in rows if c["category"] == "VIOLATION"]
            self.assertCountEqual([(c["dest"], c.get("sync_stages")) for c in hits],
                                  [("top.m", 2), ("top.r", None)])
            self.assertEqual([c["id"] for c in hits], ["VIOLATION-1", "VIOLATION-2"])

    def test_reset_release_requires_matching_edges_and_unconditional_loads(self):
        first = ff("s", "1", "event_n", "clk_b")
        second = ff("r", "s", "event_n", "clk_b")
        for a, b in ((first, ff("r", "s", "event_n", "clk_b", high=True)),
                     (first, ff("r", "s", "event_n", "clk_b", init="1")),
                     (first, second.replace("else r", "else if (sel) r")),
                     (first, second.replace("r <= 0", "if (sel) r <= 0")),
                     (first, second.replace("r <= s", "r <= s & event_n")),
                     (first.replace("s <= 1", "s <= 0"), second),
                     (first.replace("s <= 1", "s <= r"), second),
                     (first.replace("s <= 1", "s = 1"), second)):
            with self.subTest(a=a, b=b):
                body = "logic event_n, s;" + ff("event_n", "d", None) + a + b
                rows = self.run_case(body, extended=False)
                self.assertCountEqual([c["dest"] for c in rows if c["category"] == "VIOLATION"],
                                      ["top.s", "top.r"])

    def test_release_stage_one_cannot_be_tapped_or_forked(self):
        for source, first in (("event_n", "s"), ("rst_gen_q", "rst_s")):
            body = (f"logic {source}, {first}, t;" + ff(source, "d", None)
                    + ff(first, "1", source, "clk_b") + ff("t", first, source, "clk_b"))
            for tap in (f"assign q = {first} ^ t;", f"buf(q, {first});",
                        f"wire a = {first} ^ d; buf(q, a);",
                        f"wire rst_n = {first} & sel;" + ff("q", "e", "rst_n", "clk_b"),
                        f"wire a = {first} & sel;" + ff("q", "e", None, "a"),
                        f"always_ff @(posedge clk_b) if ({first}) q <= e;",
                        ff("q", "d", first, "clk_b"), ff("q", first, source, "clk_b"),
                        ff("q", first + " ^ d", None, "clk_b")):
                with self.subTest(source=source, tap=tap):
                    rows = self.run_case(body + tap, extended=False)
                    self.assertIn(("top." + source, "top." + first),
                                  [(c["source"], c["dest"]) for c in rows if c["category"] == "VIOLATION"])

    def test_release_requires_a_unique_driver_at_every_step(self):
        body = "logic event_n, s;" + ff("event_n", "d", None) + ff("s", "1", "event_n", "clk_b")
        for alias, value, pin, high in (("wand a = event_n; assign a = e;", "s", "a", False),
                                        ("wand a = event_n; buf(a, e);", "s", "a", False),
                                        ("wire a = event_n; assign {a} = e;", "s", "a", False),
                                        ("wor a = ~event_n; assign a = e;", "s", "a", True),
                                        ("wire a = event_n; assign a = d & sel;", "s", "a", False),
                                        ("wand a = s; assign a = e;", "a", "event_n", False)):
            with self.subTest(alias=alias):
                rows = self.run_case(body + alias + ff("q", value, pin, "clk_b", high), extended=False)
                self.assertIn("top.s", [c["dest"] for c in rows if c["category"] == "VIOLATION"])
                if pin == "a":
                    self.assertFalse([c for c in rows if c["dest"] == "top.q" and c["rule"] == "Ac_cdc06"])

    def test_gray_counter_reset_pins_require_matching_levels(self):
        body = """
logic [2:0] count, g, m, n;
wire [2:0] step = count + 3'd1;
always_ff @(posedge clk_a or negedge rst_a_n)
  if (!rst_a_n) count <= 0; else count <= step;
always_ff @(posedge clk_a or posedge rst_hi)
  if (rst_hi) g <= 0; else g <= (step >> 1) ^ step;
always_ff @(posedge clk_b) begin m <= g; n <= m; end
"""
        mixed = "wor rst_hi = ~rst_a_n; assign rst_hi = e;"
        shared = body.replace("negedge rst_a_n", "posedge rst_hi").replace("!rst_a_n", "rst_hi")
        for rtl, expected in (("wire rst_hi = ~rst_a_n;" + body, "INFO"),
                              ("wire rst_hi = ~rst_b_n;" + body, "CAUTION"),
                              (mixed + body, "CAUTION"), (mixed + shared, "INFO")):
            with self.subTest(rtl=rtl):
                [row] = self.run_case(rtl, extended=False)
                self.assertEqual((row["source"], row["category"]), ("top.g", expected))

    def test_async_guard_is_not_data(self):
        for name in ("clear_n", "rst_sync_n"):
            body = ("logic s1, " + name + ";\n" + ff("s1", "1'b1")
                    + ff(name, "s1") + ff("q", "d", name))
            self.assertFalse(self.findings("Rdc_crossing", body))

    def test_async_guard_distinguished_from_functional_use(self):
        release = "logic s1, clear_n;" + ff("s1", "1'b1") + ff("clear_n", "s1")
        for expr in ("clear_n & d", "clear_n ? d : e"):
            rows = self.run_case(release + ff("q", expr, "clear_n"))
            self.assertIn("Reset_data", {r["rule"] for r in rows})
            self.assertIn("Rdc_crossing", {r["rule"] for r in rows})
        nested = ff("q", "d", "clear_n").replace("else q", "else if (clear_n & sel) q")
        self.assertTrue(self.findings("Rdc_crossing", release + nested))
        nested = nested.replace("clear_n & sel", "en")
        for enable, live in (("clear_n & sel", True), ("sel", False)):
            body = release + f"wire en = {enable};" + nested
            self.assertEqual(bool(self.findings("Rdc_crossing", body)), live)

    def test_partial_source_reset(self):
        for bit in (0, 1):
            for read in ("x[0]", "x[1]", "|x"):
                with self.subTest(bit=bit, read=read):
                    body = f"""
logic [1:0] x;
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) x[{bit}] <= 0; else x <= {{d,e}};
""" + ff("q", read, "rst_b_n")
                    hits = self.findings("Rdc_crossing", body)
                    self.assertEqual(len(hits), int(read == "|x" or read == f"x[{bit}]"))
                    if hits:
                        self.assertIn(f"[{bit}] -> [0]", hits[0]["rationale"])

    def test_partial_destination_reset(self):
        for bit in (0, 1):
            body = ff("q", "d") + ff("r", "e") + f"""
logic [1:0] x;
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) x[{bit}] <= 0; else x <= {{q,r}};
"""
            [hit] = self.findings("Rdc_crossing", body)
            self.assertEqual(hit["source"], "top.q" if bit == 0 else "top.r")
            self.assertIn(f"[0] -> [{1 - bit}]", hit["rationale"])
            self.assertIn(" -> none", hit["rationale"])
            self.assertEqual(hit["path"][-1], "top.x")

    def test_partial_reset_preserves_lane_mapping(self):
        body = """
logic [3:0] x, y;
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) x[2:1] <= 0; else x <= {d,e,d,e};
always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) y[1:0] <= 0; else y <= x;
"""
        [hit] = self.findings("Rdc_crossing", body)
        self.assertIn("[2] -> [2]", hit["rationale"])
        self.assertNotIn("[1] -> [1]", hit["rationale"])
        self.assertFalse(self.findings("Rdc_crossing", body.replace("y[1:0]", "y[2:1]")))

    def test_packed_reset_cone_through_port(self):
        defs = """
module child(input logic clk_a, d, input logic [0:1] rst_bus, output logic q);
""" + ff("q", "d", "rst_bus[1]") + "endmodule\n"
        for source, risky in (("rst_a_n & sel", True), ("rst_a_n", False)):
            body = f"child u(clk_a, d, {{rst_b_n, {source}}}, q);"
            self.assertEqual(bool(self.findings("Reset_logic", body, prefix=defs)), risky)

    def test_packed_reset_cone(self):
        for packed, bit in (("[1:0]", 0), ("[0:1]", 1), ("[4:3]", 3)):
            with self.subTest(packed=packed):
                wire = f"wire {packed} rst_bus = {{rst_b_n,VALUE}};"
                reset = f"rst_bus[{bit}]"
                [hit] = self.findings("Reset_logic", wire.replace("VALUE", "rst_a_n & sel") + ff("q", "d", reset))
                self.assertIn("top.sel", hit["rationale"])
                self.assertNotIn("top.rst_b_n", hit["rationale"])
                tied = wire.replace("VALUE", "1'b1") + ff("q", "d", reset) + ff("r", "q")
                self.assertTrue(self.findings("Reset_constant", tied))
                self.assertFalse(self.findings("Rdc_crossing", tied))
                inverted = wire.replace("VALUE", "~rst_a_n") + ff("q", "d", reset, high=True) + ff("r", "q")
                self.assertFalse(self.findings("Rdc_crossing", inverted))

    def test_rdc_data_and_control(self):
        for expr, reset, role in (("q", "rst_b_n", "data"), ("q", None, "data"),
                                  ("q ? e : r", "rst_b_n", "control")):
            with self.subTest(expr=expr, reset=reset):
                [hit] = self.findings("Rdc_crossing", ff("q", "d") + ff("r", expr, reset))
                self.assertEqual((hit["source"], hit["dest"], hit["category"]), ("top.q", "top.r", "CAUTION"))
                self.assertEqual(hit["source_domain"], hit["dest_domain"])
                for detail in ("top.rst_a_n", "top." + reset if reset else "none", role):
                    self.assertIn(detail, hit["rationale"])

    def test_rdc_uses_the_declared_capture_domain(self):
        for rules, edge, reset, expected in (
            (SGDC, "posedge", "rst_b_n", "Rdc_crossing"),
            (SGDC, "posedge", "rst_a_n", None),
            (ASYNC, "posedge", "rst_b_n", "Ac_cdc01"),
            (SGDC, "negedge", "rst_b_n", "Ac_cdc01"),
            (SGDC.replace("10 -domain D -tag B", "20 -domain D -tag B"), "posedge", "rst_b_n", "Ac_cdc01"),
            (SGDC.replace("-tag B", "-tag B -edge {1 6}"), "posedge", "rst_b_n", "Ac_cdc01"),
        ):
            with self.subTest(rules=rules, edge=edge, reset=reset):
                body = ff("q", "d") + ff("r", "q", reset, "clk_b").replace("posedge", edge)
                hits = [h for h in self.run_case(body, sgdc=rules)
                        if (h["source"], h["dest"]) == ("top.q", "top.r")]
                self.assertEqual([h["rule"] for h in hits], [expected] if expected else [])
                if expected == "Rdc_crossing":
                    self.assertEqual(hits[0]["category"], "CAUTION")
                    self.assertEqual((hits[0]["source_domain"], hits[0]["dest_domain"]), ("A", "B"))

    def test_sgdc_release_stages_and_receiver(self):
        for second in ("clk_a", "clk_b"):
            with self.subTest(second=second):
                body = ("logic rst_s1, rst_s2;\n" + ff("rst_s1", "1'b1")
                        + ff("rst_s2", "rst_s1", clock=second) + ff("q", "d", "rst_s2", "clk_b"))
                hits = self.run_case(body, sgdc=SGDC)
                self.assertFalse([h for h in hits if h["rule"] == "Ac_cdc06"])
                [release] = [h for h in hits if h["rule"] == "Reset_release" and h["dest"] == "top.q"]
                self.assertEqual((release["category"], release.get("sync_stages")), ("INFO", 2))
                self.assertFalse([h for h in self.findings("Reset_release", body, sgdc=ASYNC)
                                  if h.get("sync_stages") == 2])

    def test_release_rejects_blocking_and_delayed_stages(self):
        body = chain() + ff("q", "d", "rst_s2")
        for original, changed in (("rst_s1 <=", "rst_s1 ="), ("rst_s2 <=", "rst_s2 <= #1"),
                                  ("posedge clk_a or", "posedge clk_a iff sel or")):
            with self.subTest(changed=changed):
                rows = self.findings("Reset_release", body.replace(original, changed),
                                     sgdc=SGDC + "reset -name rst_a_n -value 0\n")
                self.assertFalse([r for r in rows if r.get("sync_stages") == 2])

    def test_sgdc_independent_release_chains(self):
        body = (chain() + ff("q", "d", "rst_s2")
                + (chain("t") + ff("r", "e", "rst_t2")).replace("clk_a", "clk_b"))
        [duplicate] = self.findings("Reset_duplicate", body, sgdc=SGDC)
        self.assertEqual((duplicate["source_domain"], duplicate["dest_domain"]), ("A", "B"))
        self.assertFalse(self.findings("Reset_duplicate", body, sgdc=ASYNC))

    def test_sgdc_alias_reset_keeps_declared_receivers(self):
        for high in (False, True):
            body = (f"wire pin = {'~' if high else ''}rst_a_n;\n" + ff("q", "d", "pin", high=high)
                    + ff("r", "e", "pin", "clk_b", high))
            with self.subTest(high=high):
                rules = ASYNC + f"reset -name pin -value {int(high)} -async\n"
                report = self.run_case(body, sgdc=rules)
                self.assertFalse([r for r in report if r["rule"] == "Port_unsync"])
                rows = [r for r in report if r["rule"] == "Reset_release"]
                self.assertCountEqual([(r["category"], r["path"]) for r in rows],
                                      [("VIOLATION", ["top.q"]), ("VIOLATION", ["top.r"])])
                source = "top.pin" if high else "top.rst_a_n"
                self.assertTrue(all(r["source"] == source for r in rows))

    def test_local_reset_release_names_a_receiver_on_the_declared_branch(self):
        for first in (True, False):
            sibling = ff("other", "d")
            local = ff("q", "d", "pin_n") + ff("r", "e", "pin_n", "clk_b")
            body = "logic other; wire pin_n = rst_a_n;\n" + (sibling + local if first else local + sibling)
            with self.subTest(sibling_first=first):
                rows = self.findings("Reset_release", body, sgdc=ASYNC + "reset -name pin_n -value 0 -async\n")
                self.assertCountEqual([(r["dest"], r["path"]) for r in rows if r["category"] == "VIOLATION"],
                                      [("top.q", ["top.q"]), ("top.r", ["top.r"])])

    def test_redeclared_reset_preserves_only_the_named_external_branch(self):
        body = ("wire inv = ~rst_a_n, pin_n = ~inv; logic other;\n" + ff("q", "d", "pin_n")
                + ff("r", "e") + ff("other", "sel", clock="clk_b"))
        alias = "reset -name inv -value 1 -async\nreset -name pin_n -value 0 -async\n"
        model = "reset_synchronizer -name pin_n -reset rst_a_n -clock A -value 0\n"
        for rules in (RESET + alias, alias + RESET):
            with self.subTest(rules=rules):
                rows = self.run_case(body, sgdc=rules + model)
                self.assertFalse([r for r in rows if r["rule"] in ("Setup_constraint", "Setup_port")])
                self.assertCountEqual([(r["category"], r["path"]) for r in rows if r["rule"] == "Reset_release"],
                                      [("INFO", ["top.q"]), ("VIOLATION", ["top.r"]), ("VIOLATION", ["top.other"])])

    def test_redeclared_reset_cannot_create_an_external_contract(self):
        model = "reset_synchronizer -name pin_n -reset rst_a_n -clock A -value 0\n"
        pin = "reset -name pin_n -value 0 -async\n"
        for driver, rules in (("rst_a_n", ASYNC), ("rst_a_n", RESET.replace("-async\n", "-sync\n")),
                              ("rst_a_n", RESET.replace("-value 0", "-value 1")), ("rst_a_n & sel", RESET)):
            with self.subTest(driver=driver, rules=rules):
                body = f"wire pin_n = {driver};\n" + ff("q", "d", "pin_n")
                rows = self.run_case(body, sgdc=rules + pin + model)
                self.assertTrue(any(r["rule"] == "Setup_constraint" for r in rows))
                self.assertFalse(any(r["rule"] == "Reset_release" and "assumed" in r["rationale"] for r in rows))

    def test_external_reset_synchronizer_accepts_only_the_declared_lane(self):
        rtl = """module top(input logic clk_a, clk_b, input logic [1:0] rst_a_n, input logic d,
                           output logic q, r);
wire clear_n = rst_a_n[0];
""" + ff("q", "d", "clear_n") + ff("r", "d", "clear_n", "clk_b") + "endmodule"
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            for bit in (0, 1):
                with self.subTest(bit=bit):
                    sgdc = (ASYNC + "reset -name rst_a_n[0] -value 0 -async\n"
                            "reset -name rst_a_n[1] -value 0 -async\n"
                            f"reset_synchronizer -name clear_n -reset rst_a_n[{bit}] -clock A -value 0\n")
                    Path(tmp, "clocks.sgdc").write_text(sgdc)
                    proc = subprocess.run([BINARY, "cdc", "--top", "top", "top.sv", "--extended-checks",
                                           "--sgdc", "clocks.sgdc", "--format", "json", "-o", "out", "-q"],
                                          cwd=tmp, text=True, capture_output=True, check=False)
                    self.assertIn(proc.returncode, range(255), proc.stderr)
                    rows = json.loads(Path(tmp, "out/cdc_report.json").read_text())["crossings"]
                    assumed = [r["dest"] for r in rows if r["rule"] == "Reset_release" and "assumed" in r["rationale"]]
                    self.assertEqual(assumed, ["top.q"] if bit == 0 else [])
                    self.assertTrue(any(r["rule"] == "Reset_release" and r["dest"] == "top.r"
                                        and r["category"] == "VIOLATION" for r in rows))

    def test_external_reset_synchronizer_is_scoped_to_the_capture_clock(self):
        body = "wire pin_n=rst_a_n;\n" + ff("q", "d", "pin_n") + ff("r", "e", "pin_n", "clk_b")
        for clock in ("A", "clk_a"):
            with self.subTest(clock=clock):
                rules = RESET + f"reset_synchronizer -name pin_n -reset rst_a_n -clock {clock} -value 0\n"
                rows = self.run_case(body, sgdc=rules)
                self.assertFalse([c for c in rows if c["rule"] == "Setup_constraint"])
                pins = {r["dest"]: r for r in rows if r["rule"] == "Reset_release"}
                self.assertEqual(pins["top.r"]["category"], "VIOLATION")
                assumed = pins["top.q"]
                self.assertEqual(assumed["category"], "INFO")
                self.assertEqual(assumed["path"], ["top.q"])
                self.assertIn("reset_synchronizer", assumed["rationale"])
                self.assertIn("assum", assumed["rationale"])
                self.assertNotIn("sync_stages", assumed)

    def test_external_reset_synchronizer_stops_at_sibling_branches(self):
        prefix = """
module leaf(input logic clk, clear, d, output logic val);
always_ff @(posedge clk or posedge clear) if (clear) val <= 0; else val <= d;
endmodule
"""
        body = """
wire inv = ~rst_a_n;
logic other;
leaf u(clk_a, inv, d, q);
leaf v(clk_a, inv, e, r);
""" + ff("other", "sel", clock="clk_b")
        rules = RESET + "reset_synchronizer -name top.u.clear -reset rst_a_n -clock A -value 1\n"
        rows = self.findings("Reset_release", body, prefix=prefix, sgdc=rules)
        self.assertCountEqual([(c["category"], c["path"]) for c in rows],
                              [("INFO", ["top.u.val", "top.q"]), ("VIOLATION", ["top.v.val", "top.r"]),
                               ("VIOLATION", ["top.other"])])

    def test_external_reset_synchronizers_on_one_line_are_independent(self):
        body = ("wire left_n=rst_a_n, right_n=rst_a_n;\n" + ff("q", "d", "left_n")
                + ff("r", "e", "right_n"))
        rules = RESET + "; ".join(f"reset_synchronizer -name {name} -reset rst_a_n -clock A -value 0"
                                  for name in ("left_n", "right_n", "missing1", "missing2"))
        rows = self.run_case(body, sgdc=rules)
        self.assertCountEqual([(c["source"], c["path"]) for c in rows if c["rule"] == "Reset_release"],
                              [("top.left_n", ["top.q"]), ("top.right_n", ["top.r"])])
        warnings = [c for c in rows if c["rule"] == "Setup_constraint"]
        self.assertCountEqual([c["dest"] for c in warnings], ["top.missing1", "top.missing2"])
        self.assertEqual(len({c["id"] for c in warnings}), 2)

    def test_external_reset_synchronizer_requires_an_unambiguous_alias(self):
        rules = RESET + "reset_synchronizer -name pin_n -reset rst_a_n -clock A -value 0\n"
        body = "wire inv = ~pin_n;\n" + ff("q", "d", "inv", high=True) + ff("r", "e", "pin_n", "clk_b")
        for driver, matches in (("wire pin_n=rst_a_n;", True),
                                ("wand pin_n=rst_a_n; assign pin_n=d;", False),
                                ("wire pin_n=rst_a_n; buf(pin_n,d);", False)):
            with self.subTest(driver=driver):
                rows = self.run_case(driver + body, sgdc=rules)
                assumed = [c["path"] for c in rows if c["rule"] == "Reset_release"
                           and "reset_synchronizer" in c["rationale"]]
                self.assertEqual(assumed, [["top.q"]] if matches else [])
                self.assertEqual(any(c["rule"] == "Setup_constraint" for c in rows), not matches)

    def test_unmatched_external_reset_synchronizer_cannot_mask_a_release(self):
        decl = "reset_synchronizer -name pin_n -reset rst_a_n -clock A -value 0\n"
        body = "wire pin_n=rst_a_n;\n" + ff("q", "d", "pin_n") + ff("r", "e", clock="clk_b")
        for change, changed in (("-name pin_n", "-name rst_b_n"), ("-reset rst_a_n", "-reset rst_b_n"),
                                ("-value 0", "-value 1"), ("-clock A", "-clock missing"),
                                ("posedge clk_a", "negedge clk_a")):
            with self.subTest(change=change):
                rows = self.run_case(body.replace(change, changed), sgdc=RESET + decl.replace(change, changed))
                self.assertEqual(sum(c["category"] == "VIOLATION" and c["rule"] == "Reset_release"
                                     for c in rows), 2)
                self.assertTrue(any(c["rule"] == "Setup_constraint" and c["category"] == "CAUTION"
                                    and "reset_synchronizer" in c["rationale"] for c in rows))

    def test_external_reset_synchronizer_requires_a_distinct_output(self):
        body = "wire pin_n=rst_a_n;\n" + ff("q", "d") + ff("r", "e", "pin_n", "clk_b")
        for clock in ("A", "B"):
            with self.subTest(clock=clock):
                rule = f"reset_synchronizer -name top.rst_a_n -reset rst_a_n -clock {clock} -value 0\n"
                rows = self.run_case(body, sgdc=RESET + rule)
                self.assertCountEqual([r["dest"] for r in rows if r["rule"] == "Reset_release"
                                       and r["category"] == "VIOLATION"], ["top.q", "top.r"])
                warning, = (c for c in rows if c["rule"] == "Setup_constraint")
                self.assertEqual(warning["category"], "CAUTION")
                self.assertIn("distinct", warning["rationale"])

    def test_external_reset_synchronizer_preserves_visible_design_faults(self):
        rules = RESET + "reset_synchronizer -name rst_x -reset rst_a_n -clock A -value 0\n"
        for driver, rule in (("wire rst_x = rst_a_n & sel;", "Reset_logic"),
                             ("wire rst_x = 1'b0;", "Reset_constant"),
                             ("logic rst_x;" + ff("rst_x", "1'b1"), "Reset_release"),
                             ("logic rst_x;" + ff("rst_x", "e", clock="clk_b"), "Ac_cdc06")):
            with self.subTest(driver=driver):
                rows = self.run_case(driver + ff("q", "d", "rst_x"), sgdc=rules)
                self.assertTrue(any(c["rule"] == rule and c["dest"] == "top.q" and c["category"] != "INFO"
                                    for c in rows))
                self.assertTrue(any(c["rule"] == "Setup_constraint" and c["category"] == "CAUTION"
                                    and "reset_synchronizer" in c["rationale"] for c in rows))

    def test_release_domain_exceptions_are_pairwise(self):
        rules = (SGDC + "clock -name sel -period 10 -domain D -tag C\n"
                 "sg_clock_group -asynchronous -group1 A -group2 C\n")
        body = ("logic rst_s1, rst_s2;\n" + ff("rst_s1", "1'b1")
                + ff("rst_s2", "rst_s1", clock="clk_b") + ff("q", "d", "rst_s2", "sel"))
        [release] = [h for h in self.findings("Reset_release", body, sgdc=rules) if h["dest"] == "top.q"]
        self.assertEqual(release["category"], "CAUTION")

    def test_rdc_same_effective_reset(self):
        for expr, high in (("rst_a_n", False), ("!rst_a_n", True), ("~(~rst_a_n)", False),
                           ("1'b1 ? rst_a_n : rst_b_n", False)):
            with self.subTest(expr=expr):
                body = f"wire rst_n = {expr};\n" + ff("q", "d") + ff("r", "q", "rst_n", high=high)
                self.assertFalse(self.findings("Rdc_crossing", body))
        self.assertFalse(self.findings("Rdc_crossing", ff("q", "d", None) + ff("r", "q")))

    def test_rdc_selected_bit_through_port(self):
        child = """
module child(input logic clk_a, rst_a_n, d, output logic q);
""" + ff("q", "d") + "endmodule\n"
        for bit in (0, 1):
            with self.subTest(bit=bit):
                body = ("wire [1:0] resets = {rst_b_n, rst_a_n};\n"
                        f"child u(clk_a, resets[{bit}], d, q);\n" + ff("r", "q"))
                self.assertEqual(len(self.findings("Rdc_crossing", body, prefix=child)), bit)

    def test_release_stages_and_bypass(self):
        [raw] = self.findings("Reset_release", ff("q", "d"))
        self.assertEqual(raw["category"], "INFO")
        self.assertIn("unknown", raw["rationale"])
        first = "logic rst_s1;\n" + ff("rst_s1", "1'b1") + ff("q", "d", "rst_s1")
        [short] = self.findings("Reset_release", first)
        self.assertEqual((short["category"], short["dest"], short["sync_stages"]), ("CAUTION", "top.q", 1))
        valid = chain() + ff("q", "d", "rst_s2")
        [full] = self.findings("Reset_release", valid)
        self.assertEqual((full["category"], full["sync_stages"]), ("INFO", 2))
        [more] = self.findings("Reset_release", valid, "--sync-stages", "3")
        self.assertEqual(more["category"], "CAUTION")
        hits = self.run_case(valid + ff("r", "e", "rst_s1"))
        self.assertEqual([h["dest"] for h in hits if h["category"] == "CAUTION"], ["top.r"])

    def test_combination_can_glitch_at_the_chain_input(self):
        body = ("wire rst_gate = rst_a_n & sel;" + chain(reset="rst_gate")
                + ff("q", "d", "rst_s2"))
        [hit] = self.findings("Reset_logic", body)
        self.assertEqual(hit["source"], "top.rst_gate")

    def test_reset_chain_requires_unconditional_release_and_correct_levels(self):
        for expr in ("d", "1'b0"):
            with self.subTest(expr=expr):
                body = "logic rst_s1, rst_s2;\n" + ff("rst_s1", expr) + ff("rst_s2", "rst_s1") + ff("q", "d", "rst_s2")
                self.assertFalse([h for h in self.findings("Reset_release", body) if h.get("sync_stages") == 2])
        body = ("logic rst_s1, rst_s2;" + ff("rst_s1", "1'b1") +
                ff("rst_s2", "rst_s1").replace("else rst_s2", "else if (sel) rst_s2") +
                ff("q", "d", "rst_s2"))
        self.assertFalse([h for h in self.findings("Reset_release", body) if h.get("sync_stages") == 2])
        active = ("logic rst_hi1, rst_hi2;" + ff("rst_hi1", "1'b0", high=True, init="1") +
                  ff("rst_hi2", "rst_hi1", high=True, init="1") + ff("q", "d", "rst_hi2", high=True))
        self.assertEqual([c.get("sync_stages") for c in self.findings("Reset_release", active)], [2])

    def test_duplicate_chains_vs_shared_endpoint(self):
        common = chain() + ff("q", "d", "rst_s2")
        self.assertFalse(self.findings("Reset_duplicate", common + ff("r", "e", "rst_s2")))
        self.assertFalse(self.findings("Reset_duplicate", common + chain("t", "rst_b_n") + ff("r", "e", "rst_t2")))
        [hit] = self.findings("Reset_duplicate", common + chain("t") + ff("r", "e", "rst_t2"))
        self.assertEqual({hit["source"], hit["dest"]}, {"top.rst_s2", "top.rst_t2"})

    def test_foreign_driver_reported_once(self):
        body = chain() + ff("q", "d", "rst_s2", "clk_b")
        hits = [h["rule"] for h in self.run_case(body) if h["category"] == "VIOLATION" and h["dest"] == "top.q"]
        self.assertEqual(hits, ["Ac_cdc06"])

    def test_logic_grouped_and_mux_domain(self):
        sinks = ff("q", "d", "rst_y") + ff("r", "e", "rst_y")
        for logic in ("wire rst_y = mode ? rst_a_n : rst_b_n;",
                      "logic rst_y; always_comb if(mode) rst_y=rst_a_n; else rst_y=rst_b_n;"):
            with self.subTest(logic=logic):
                body = "logic mode;" + ff("mode", "sel", None, "clk_b") + logic + sinks
                [hit] = self.findings("Reset_logic", body)
                for detail in ("top.rst_a_n", "top.rst_b_n", "top.mode", "clk_b", "2 pins"):
                    self.assertIn(detail, hit["rationale"])
        for expr in ("1'b0 ? rst_b_n : rst_a_n", "!rst_a_n", "rst_a_n"):
            self.assertFalse(self.findings("Reset_logic", f"wire rst_y = {expr};" + sinks))
        [join] = self.findings("Reset_logic", "wire a = rst_a_n & d, b = rst_a_n & sel, rst_y = a | b;" + sinks)
        self.assertIn("reconverges", join["rationale"])
        self.assertIn("top.rst_a_n", join["rationale"])

    def test_reset_as_data_and_guard(self):
        ordinary = ff("q", "d")
        self.assertFalse(self.findings("Reset_data", ordinary + ff("r", "q")))
        for body in (ff("r", "rst_a_n & e", None), ff("r", "rst_a_n & e"),
                     "wire ctrl = rst_a_n & e; always_ff @(posedge clk_a) if(ctrl) r <= d;",
                     "logic t; always_ff @(posedge clk_a) begin t = rst_a_n & e; r <= t; end",
                     "logic t; always_ff @(posedge clk_a) begin t = rst_a_n; if (t) r <= d; end",
                     "always_ff @(posedge clk_a) begin automatic logic t; t = rst_a_n; r <= t; end"):
            with self.subTest(body=body):
                [hit] = self.findings("Reset_data", ordinary + body)
                self.assertEqual((hit["source"], hit["dest"]), ("top.rst_a_n", "top.r"))

    def test_mixed_style_and_polarity(self):
        ordinary = ff("q", "d")
        mixed = ordinary + "always_ff @(posedge clk_a) if (!rst_a_n) r <= 0; else r <= e;"
        self.assertEqual(len(self.findings("Reset_style", mixed)), 1)
        self.assertFalse(self.findings("Reset_data", mixed))
        self.assertEqual(len(self.findings("Reset_polarity", ordinary + ff("r", "e", high=True))), 1)
        inverted = ordinary + "wire rst_inv = !rst_a_n;" + ff("r", "e", "rst_inv", high=True)
        self.assertFalse(self.findings("Reset_polarity", inverted))

    def test_constant_connection_is_not_unknown(self):
        for level, state in ((0, "asserted"), (1, "inactive")):
            body = f"wire tied = 1'b{level}, rst_n = tied;" + ff("q", "d", "rst_n") + ff("r", "q")
            [hit] = self.findings("Reset_constant", body)
            self.assertIn(state, hit["rationale"])
            self.assertFalse(self.findings("Rdc_crossing", body))

    def test_clocked_release_taps_are_not_independent_chains(self):
        body = ("logic rst_s3;" + chain() + ff("rst_s3", "rst_s2")
                + ff("q", "d", "rst_s2") + ff("r", "e", "rst_s3"))
        self.assertFalse(self.findings("Reset_duplicate", body))

    def test_no_asynchronous_write_is_not_an_async_source(self):
        body = """logic tmp;
always_ff @(posedge clk_a or negedge rst_a_n)
  if (!rst_a_n) tmp <= 0; else begin tmp <= e; q <= d; end
""" + ff("r", "q", "rst_b_n")
        self.assertFalse(self.findings("Rdc_crossing", body))

    def test_nonstandard_async_event_and_vector_bit(self):
        body = ("wire clear_n = rst_a_n; logic [3:0] source;\n"
                + ff("source", "{d, e, d, e}", "clear_n") + ff("r", "source[2]", "rst_b_n"))
        [hit] = self.findings("Rdc_crossing", body)
        self.assertIn("top.rst_a_n", hit["rationale"])
        self.assertIn("[2] -> [0]", hit["rationale"])

    def test_source_domain_preserved_through_fixed_selection(self):
        text = "logic local_n;" + ff("local_n", "d", None, "clk_b")
        for expr in ("1'b0 ? rst_a_n : local_n", "local_n"):
            body = text + f"wire rst_y = {expr};" + ff("q", "e", "rst_y")
            # The fixed-select route stays a Reset_release CAUTION; the
            # direct route is an Ac_cdc06 VIOLATION. Either way the source
            # domain is the selected driver's.
            hits = [h for h in self.run_case(body)
                    if h["category"] in ("CAUTION", "VIOLATION") and h["dest"] == "top.q"]
            self.assertEqual(len(hits), 1)
            self.assertEqual(hits[0]["source_domain"], "clk_b")

    def test_static_mode_selects_one_reset_through_a_port(self):
        child = """
module child(input logic clk_a, rst_a_n, rst_b_n, mode, d, output logic q);
wire rst_n = mode ? rst_b_n : rst_a_n;
""" + ff("q", "d", "rst_n") + "endmodule\n"
        for bit in (0, 1):
            body = f"child u(clk_a, rst_a_n, rst_b_n, 1'b{bit}, d, q);\n" + ff("r", "q")
            self.assertFalse(self.findings("Reset_logic", body, prefix=child))
            self.assertEqual(len(self.findings("Rdc_crossing", body, prefix=child)), bit)

    def test_reset_behind_a_gate_and_data_use_have_a_common_source(self):
        body = "wire rst_y = rst_a_n & sel;\n" + ff("q", "d & rst_a_n", "rst_y")
        [hit] = self.findings("Reset_data", body)
        self.assertEqual(hit["source"], "top.rst_a_n")

    def test_packed_reset_shift_register(self):
        shift = "logic [1:0] stages;\n" + ff("stages", "{stages[0], 1'b1}")
        for bit in (0, 1):
            with self.subTest(bit=bit):
                body = shift + f"wire rst_y = stages[{bit}];\n" + ff("q", "e", "rst_y")
                [hit] = self.findings("Reset_release", body)
                self.assertEqual(hit["sync_stages"], bit + 1)
                self.assertEqual(hit["category"], "INFO" if bit else "CAUTION")

    def test_reverse_shift_and_nonshift_registers(self):
        for expr, stages in (("{1'b1, bank[2:1]}", 3), ("{bank[2:1], 1'b1}", None),
                             ("{d, bank[2:1]}", None), ("{1'b1, bank[1:0]}", None)):
            with self.subTest(expr=expr):
                body = ("logic [2:0] bank;" + ff("bank", expr) + "wire rst_y = bank[0];"
                        + ff("q", "d", "rst_y"))
                [hit] = [h for h in self.findings("Reset_release", body) if h["dest"] == "top.q"]
                self.assertEqual(hit.get("sync_stages"), stages)

    def test_packed_struct_fields_are_projected_across_ports(self):
        defs = """
typedef struct packed { logic rst_x_n, rst_y_n; } bundle_t;
module child(input logic clk_a, d, input bundle_t ctrl, output logic q);
""" + ff("q", "d", "ctrl.rst_x_n") + "endmodule\n"
        for source, count in (("rst_a_n", 0), ("rst_b_n", 1)):
            for assign in (f"assign ctrl.rst_x_n={source}; assign ctrl.rst_y_n=rst_b_n;",
                           f"assign ctrl='{{rst_y_n: rst_b_n, rst_x_n: {source}}};"):
                with self.subTest(assign=assign):
                    body = "bundle_t ctrl;" + assign + " child u(clk_a,d,ctrl,q);" + ff("r", "q")
                    self.assertEqual(len(self.findings("Rdc_crossing", body, prefix=defs)), count)

    def test_no_false_warning_on_constant_guarded_reset_driver(self):
        body = ("wire cfg = 1'b1; logic rst_n; "
                "always_comb if (cfg) rst_n=rst_a_n; else rst_n=rst_b_n;"
                + ff("q", "d", "rst_n") + ff("r", "q"))
        self.assertFalse(self.findings("Rdc_crossing", body))
        self.assertFalse(self.findings("Reset_logic", body))

    def test_reset_chain_does_not_report_first_stage_data_tap_twice(self):
        hits = self.run_case(chain() + ff("q", "d", "rst_s2") + ff("r", "rst_s1", None))
        self.assertEqual(sum(h["category"] == "CAUTION" and h["dest"] == "top.r" for h in hits), 1)
        self.assertFalse(any(h["category"] == "CAUTION" and h["dest"] == "top.q" for h in hits))

    def test_nested_enable_is_not_the_reset_guard(self):
        body = ("wire enable = rst_a_n & e;"
                "always_ff @(posedge clk_a or negedge rst_a_n) "
                "if (!rst_a_n) q<=0; else if (enable) q<=d;")
        [hit] = self.findings("Reset_data", body)
        self.assertIn("control", hit["rationale"])

    def test_blocks_that_clear_and_load_parts_of_one_register(self):
        half = ("always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) v[{0}:{1}] <= 0; "
                "else for (int i = {1}; i <= {0}; i++) v[i] <= {2};\n")
        body = "logic [3:0] v;\n" + half.format(1, 0, "d") + half.format(3, 2, "d ^ rst_a_n")
        [hit] = self.findings("Reset_data", body)
        self.assertEqual((hit["source"], hit["dest"]), ("top.rst_a_n", "top.v[*]#2"))

    def test_reset_of_a_whole_struct(self):
        """`st <= '0` resets each field, as an assignment to every one of them does."""
        def block(clock, reset, body):
            return f"always_ff @(posedge {clock} or negedge rst_a_n) if (!rst_a_n) {reset} else begin {body} end\n"

        fields = "typedef struct packed {logic a, b;} pair; pair st;\n"
        whole, apart = "st <= '0;", "begin st.a <= 0; st.b <= 0; end"
        for source, sink, rule in (
                (("clk_a", "st.a <= d; st.b <= e;"), ff("q", "st.a", "rst_b_n"), "Rdc_crossing"),
                (("clk_a", "st.a <= 1; st.b <= st.a;"), ff("q", "d", "st.b"), None),
                (("clk_b", "st.a <= 1; st.b <= st.a;"), ff("q", "d", "st.b"), "Ac_cdc06")):
            clock, body = source
            found = []
            for reset in (whole, apart):
                rows = self.run_case(fields + block(clock, reset, body) + sink, sgdc=ASYNC)
                found.append(sorted({(c["source"], c["rule"], c["category"]) for c in rows if c["category"] != "INFO"}))
            with self.subTest(rule=rule):
                self.assertEqual([found_rule for _, found_rule, _ in found[1]], [rule] if rule else [])
                self.assertEqual(*found)
        # Not if a field is left out.
        rows = self.run_case(fields + block("clk_a", "st.b <= 0;", "st.a <= d; st.b <= e;") + ff("q", "st.a", "rst_b_n"))
        self.assertNotIn("Rdc_crossing", {c["rule"] for c in rows})

    def test_clocks_and_resets_spread_over_instances(self):
        """An instance has the element that IEEE 1800-2017 23.3.3.5 gives it, a pin the one that it names."""
        flop = "module flop(input logic clk, rst_n, d, output logic q);\n" + ff("q", "d", "rst_n", "clk") + "endmodule\n"
        first = "logic a;" + ff("a", "d", None)
        for array, instances, foreign in (
                ("[1:0] v", "u[1:0]", "u[0]"), ("[1:0] v", "u[0:1]", "u[1]"), ("[0:1] v", "u[1:0]", "u[1]"),
                ("[0:1] v", "u[0:1]", "u[0]"), ("v [2]", "u[1:0]", "u[1]"), ("v [2]", "u[0:1]", "u[0]"),
                ("v [1:0]", "u[1:0]", "u[0]"), ("[5:0] v", "u[1:0][2:0]", "u[0][0]"),
                ("[1:0] v", None, "u"), ("v [2]", None, "u")):
            count = 6 if "5" in array else 2
            pins = f"{{{count}{{PIN}}}}, w[{count - 1}:0]" if instances else "PIN, w[0]"
            head = f"logic [5:0] w; assign {{q, r}} = w[1:0]; flop {instances or 'u'}("
            net = "v" if instances else "v[0]"
            others = "v[1]" if count == 2 else "v[5:1]"
            with self.subTest(array=array, instances=instances):
                # The reset of one instance comes from the other domain.
                hits = self.run_case(f"logic {array};" + ff("v[0]", "d", None) + ff(others, "'1", None, "clk_b")
                                     + f"{head}clk_b, {net}, {pins.replace('PIN', 'e')});", prefix=flop, extended=False)
                self.assertEqual([(h["source"], h["dest"], h["category"], h["rule"]) for h in hits],
                                 [("top.v[0]", f"top.{foreign}.q", "VIOLATION", "Ac_cdc06")])
                # The clock of one instance is the other one.
                hits = self.run_case(f"wire {array}; assign v[0] = clk_b;"
                                     + "".join(f"assign v[{i}] = clk_a;" for i in range(1, count)) + first
                                     + f"{head}{net}, rst_b_n, {pins.replace('PIN', 'a')});", prefix=flop, extended=False)
                self.assertEqual([(h["source"], h["dest"], h["category"], h["rule"]) for h in hits],
                                 [("top.a", f"top.{foreign}.q", "VIOLATION", "Ac_cdc01")])
                if not instances:
                    self.assertEqual(self.run_case(f"wire {array}; assign v[0] = clk_a;" + first
                                                   + f"{head}{net}, rst_b_n, {pins.replace('PIN', 'a')});", prefix=flop,
                                                   extended=False), [])

    def test_static_masks_on_resets(self):
        for value in ("1'b1 & rst_a_n", "rst_a_n | 1'b0", "rst_a_n && tie", "rst_a_n ^ 1'b0",
                      "tie ? rst_a_n : rst_b_n"):
            with self.subTest(expr=value):
                body = f"wire tie = 1'b1, rst_g_n = {value};" + ff("q", "d") + ff("r", "q", "rst_g_n")
                self.assertFalse([h["rule"] for h in self.run_case(body) if h["category"] != "INFO"])
        for expr, asserted in (("rst_a_n & 1'b0", True), ("rst_a_n | 1'b1", False)):
            body = f"wire rst_g_n = {expr};" + ff("q", "d") + ff("r", "q", "rst_g_n")
            hits = self.run_case(body)
            self.assertEqual(sum(h["rule"] == "Reset_constant" for h in hits), 1)
            self.assertEqual(any(h["rule"] == "Rdc_crossing" for h in hits), not asserted)
        for mask in ("1'bx", "1'bz", "sel"):
            body = f"wire rst_g_n = rst_a_n & {mask};" + ff("q", "d") + ff("r", "q", "rst_g_n")
            self.assertTrue(self.findings("Reset_logic", body))


if __name__ == "__main__":
    unittest.main()
