"""Clock provenance and setup diagnostics through the public CLI."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Boundaries(unittest.TestCase):
    def report(self, body, *, extra="", options=(), extended=True, files=None, all_checks=False, vector="[3:0]"):
        with tempfile.TemporaryDirectory() as tmp:
            for name, data in (files or {}).items():
                Path(tmp, name).write_text(data)
            Path(tmp, "top.sv").write_text(extra + """
module top(input logic clk_a, clk_b, sel, input logic [3:0] d,
           output logic [1:0] y);
""".replace("[3:0]", vector) + body + "\nendmodule\n")
            cmd = [BINARY, "all" if all_checks else "cdc", "--top", "top", "top.sv", "-o", "out"]
            args = ["--strict", *options]
            if extended:
                args.append("--extended-checks")
            if all_checks:
                args = [s.replace("--", "--cdc-", 1) if s.startswith("--") else s for s in args]
            proc = subprocess.run([*cmd, *args], cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            reports = list(Path(tmp, "out").rglob("cdc_report.json"))
            self.assertEqual(len(reports), 1, proc.stderr)
            report = json.loads(reports[0].read_text())
            if not all_checks:
                self.assertEqual(proc.returncode, min(254, report["summary"]["violations"] +
                                                     report["summary"]["cautions"]))
            return report

    clocks = ("current_design top\nclock -name top.clk_a -domain A -period 10\n"
              "clock -name top.clk_b -domain B -period 10\n")

    def sgdc_rows(self, rtl, *, same=False, extended=True, reset=True, all_checks=False):
        clocks = self.clocks.replace("-domain B", "-domain A") if same else self.clocks
        if reset:
            clocks += "reset -name top.sel -value 0\n"
        return self.report(rtl, options=("--sgdc", "design.sgdc"), files={"design.sgdc": clocks},
                           extended=extended, all_checks=all_checks)["crossings"]

    def test_port_and_ff_coordinates_preserve_roles(self):
        body = """logic a, b;
always_ff @(posedge clk_a) a <= d[1];
always_ff @(posedge clk_b) b <= d[1] ^ d[3];
assign y = {a ^ b, a};"""
        for combined in (False, True):
            with self.subTest(combined=combined):
                rows = self.sgdc_rows(body, all_checks=combined, reset=False)
                branches = [r for r in rows if r["rule"] == "Port_unsync"]
                self.assertEqual(len(branches), 2)
                for branch in branches:
                    self.assertEqual(branch["source"], "top.d[1]")
                    self.assertEqual((branch["source_file"], branch["source_line"], branch["source_column"]),
                                     ("top.sv", 2, 61))
                    self.assertEqual((branch["dest_file"], branch["dest_line"], branch["dest_column"]),
                                     ("top.sv", 4, 7 if branch["dest"] == "top.a" else 10))
                out, = [r for r in rows if r["rule"] == "Port_output"]
                self.assertEqual(out["dest"], "top.y[1]")
                self.assertEqual((out["dest_file"], out["dest_line"], out["dest_column"]), ("top.sv", 3, 31))

    def test_markdown_distinguishes_endpoint_and_write_sites(self):
        rtl = """module top(input logic clk_a, clk_b, load, d,
           output logic q);
    logic a;
    always_ff @(posedge clk_a) begin
        if (load) a <= d;
        else a <= 0;
    end
    always_ff @(posedge clk_b) q <= a;
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            cmd = [BINARY, "cdc", "--top", "top", "top.sv", "--format", "all", "-o", "out"]
            proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            md = Path(tmp, "out/cdc_report.md").read_text()
            self.assertIn("- Source location: top.sv:3:11", md)
            self.assertIn("- Destination location: top.sv:2:25", md)
            self.assertIn("- Source writes: top.sv:5:19, top.sv:6:14", md)
            self.assertIn("- Destination writes: top.sv:8:32", md)

    def test_reset_pin_and_data_consumers_are_distinct(self):
        for shared_reset in (False, True):
            first = ("@(posedge clk_a or negedge sel) if (!sel) a<=0; else a<=d[0];"
                     if shared_reset else "@(posedge clk_a) a<=sel;")
            rtl = f"""
logic a,b;
always_ff {first}
always_ff @(posedge clk_b) b<=sel;
assign y={{a,b}};
"""
            with self.subTest(shared_reset=shared_reset):
                rows = self.sgdc_rows(rtl)
                port, = (c for c in rows if c["rule"] == "Port_input")
                self.assertEqual(port["category"], "CAUTION")
                self.assertCountEqual(port["path"], ["top.a", "top.b"])
                self.assertIn("reset pins and data" if shared_reset else "First captures", port["rationale"])

    def test_sgdc_reset_shared_by_independent_domains(self):
        rtl = """
logic a, b, c;
always_ff @(posedge clk_a or negedge sel) if (!sel) a<=0; else a<=d[0];
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin b<=0; c<=0; end else begin b<=a; c<=b; end
assign y={a,c};
"""
        for combined in (True, False):
            rows = self.sgdc_rows(rtl, all_checks=combined)
            [port] = [c for c in rows if c["rule"] == "Port_input"]
            self.assertEqual((port["source"], port["category"]), ("top.sel", "CAUTION"))
            self.assertCountEqual(port["path"], ["top.a", "top.b", "top.c"])
            self.assertIn("reset pins", port["rationale"])
            self.assertNotIn("First captures", port["rationale"])
            self.assertIn("reset release", port["recommendation"])
            pins = {r["dest_domain"]: r for r in rows if r["rule"] == "Reset_release"}
            self.assertEqual(set(pins), {"clk_a", "clk_b"})
            for row in pins.values():
                self.assertEqual((row["source"], row["category"]), ("top.sel", "VIOLATION"))
            self.assertCountEqual(pins["clk_b"]["path"], ["top.b", "top.c"])
            self.assertFalse([r for r in rows if r["rule"] == "Port_unsync"])
        for opts in ({"same": True}, {"extended": False}, {"reset": False}):
            rows = self.sgdc_rows(rtl, **opts)
            self.assertFalse([c for c in rows if c["rule"] == "Reset_release" and c["category"] != "INFO"])

    def test_sgdc_input_has_separate_unsynchronized_destinations(self):
        rtl = """
logic a, b;
always_ff @(posedge clk_a) a <= d[1];
always_ff @(posedge clk_b) b <= d[1] ^ d[3];
assign y = {a ^ b, a};
"""
        rows = self.sgdc_rows(rtl, reset=False)
        self.assertCountEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Port_unsync"
                               and r["category"] == "VIOLATION"],
                              [("top.d[1]", "top.a"), ("top.d[1]", "top.b")])
        [out] = [r for r in rows if r["rule"] == "Port_output"]
        self.assertEqual((out["dest"], out["category"]), ("top.y[1]", "VIOLATION"))
        for opts in ({"same": True}, {"extended": False}):
            self.assertFalse([c for c in self.sgdc_rows(rtl, reset=False, **opts)
                              if c["rule"] == "Port_unsync"])

    def test_sgdc_shared_data_preserves_synchronized_branch(self):
        body = """
logic a, b, c;
always_ff @(posedge clk_a) a <= d[0];
always_ff @(posedge clk_b) begin b <= d[0]; c <= b; end
assign y={a,c};
"""
        for out, expected in (("c", ["top.a"]), ("b", ["top.a", "top.b"])):
            rows = self.sgdc_rows(body.replace("{a,c}", "{a," + out + "}"), reset=False)
            self.assertCountEqual([c["dest"] for c in rows if c["rule"] == "Port_unsync"], expected)

    def test_sgdc_port_copies_follow_only_unambiguous_wires(self):
        body = """
logic a, b, c;
wire pad=sel;
wire raw=pad;
always_ff @(posedge clk_a) a<=sel;
always_ff @(posedge clk_b) begin b<=raw; c<=b; end
assign y={a,c};
"""
        for change, protected in (("wire pad=sel;", True), ("wire pad=~sel;", False),
                                  ("wire pad=sel & d[0];", False),
                                  ("wire pad=sel; assign pad=1'b0;", False)):
            with self.subTest(change=change):
                rows = self.sgdc_rows(body.replace("wire pad=sel;", change), reset=False)
                self.assertCountEqual([(r["dest"], r["rule"]) for r in rows if r["source"] == "top.sel"
                                       and r["rule"] in ("Port_sync", "Port_unsync")],
                                      [("top.a", "Port_unsync"), ("top.b", "Port_sync" if protected else "Port_unsync")])

        leaf = """
module leaf(input logic clk, level, output logic q);
logic b, c;
always_ff @(posedge clk) begin b<=level; c<=b; end
assign q=c;
endmodule
"""
        for pin, protected in (("sel", True), ("~sel", False), ("sel ^ d[0]", False)):
            rows = self.report("""
logic a;
always_ff @(posedge clk_a) a<=sel;
assign y[0]=a;
leaf u(clk_b, PIN, y[1]);
""".replace("PIN", pin), extra=leaf, options=("--sgdc", "design.sgdc"),
                               files={"design.sgdc": self.clocks})["crossings"]
            self.assertEqual([r["rule"] for r in rows if r["dest"] == "top.u.b" and
                              r["rule"] in ("Port_sync", "Port_unsync")], ["Port_sync" if protected else "Port_unsync"])

    def test_sgdc_vector_needs_isolated_copy_on_every_lane(self):
        body = """
logic RANGE a, b, c, e;
always_ff @(posedge clk_a) begin a<=d; e<=a; end
always_ff @(posedge clk_b) begin b<=d; c<=b; end
assign y={^e,^c};
"""
        for dim in ("[3:0]", "[2:5]", "[8:5]"):
            rows = self.report(body.replace("RANGE", dim), vector=dim, options=("--sgdc", "design.sgdc"),
                               files={"design.sgdc": self.clocks})["crossings"]
            self.assertCountEqual([(r["source"], r["dest"]) for r in rows if r["rule"] == "Port_sync"],
                                  [("top.d" + dim, "top.a"), ("top.d" + dim, "top.b")])
            self.assertFalse([r for r in rows if r["rule"] == "Port_unsync"])
            self.assertEqual([r["category"] for r in rows if r["rule"] == "Port_input"], ["CAUTION"])
        rtl = body.replace("RANGE", "[3:0]")
        for rhs in ("{b[3:1],b[1]}", "b ^ 4'd1", "b[2:0]", "~b"):
            with self.subTest(rhs=rhs):
                rows = self.sgdc_rows(rtl.replace("c<=b;", "c<=" + rhs + ";"), reset=False)
                self.assertEqual([r["dest"] for r in rows if r["rule"] == "Port_unsync"], ["top.b"])
        rows = self.sgdc_rows(rtl.replace("assign y=", "logic tap; always_ff @(posedge clk_b) tap<=d[2]; assign y="),
                              reset=False)
        self.assertEqual([r["dest"] for r in rows if r["rule"] == "Port_unsync"], ["top.tap"])

    def test_sgdc_port_permutation_requires_one_copy_per_lane(self):
        body = """
logic RANGE a, b, c, e;
always_ff @(posedge clk_a) begin a<=d; e<=a; end
always_ff @(posedge clk_b) begin b<=d; c<=COPY; end
assign y={^e,^c};
"""
        def check(rtl, bounds, safe):
            rows = self.report(rtl.replace("RANGE", bounds), vector=bounds, options=("--sgdc", "design.sgdc"),
                               files={"design.sgdc": self.clocks})["crossings"]
            self.assertEqual([(r["rule"], r["category"]) for r in rows if r["dest"] == "top.b"
                              and r["rule"] in ("Port_sync", "Port_unsync")],
                             [("Port_sync", "INFO") if safe else ("Port_unsync", "VIOLATION")])
            self.assertEqual([r["category"] for r in rows if r["rule"] == "Port_input"], ["CAUTION"])

        for bounds, expr in (("[2:5]", "{b[4:5],b[2:3]}"), ("[3:0]", "{b[1],b[3],b[0],b[2]}")):
            with self.subTest(expr=expr):
                check(body.replace("COPY", expr), bounds, True)
        for expr in ("{b[3:2],b[2:1]}", "{b[2:0],b[sel]}", "{b[2:0],~b[3]}",
                     "{b[2:0],sel}", "{b[2:0],1'b0}", "{b[1:0],b[2]}"):
            with self.subTest(expr=expr):
                check(body.replace("COPY", expr), "[3:0]", False)
        rotated = body.replace("COPY", "{b[2:0],b[3]}")
        check(rotated, "[3:0]", True)
        for old, new in (("c<=", "if(sel) c<="), ("c<=", "c="), ("^c", "^c ^ b[1]"),
                         ("c<=", "c<=#1 "), ("c<=", "c<=0; c<=")):
            with self.subTest(new=new):
                check(rotated.replace(old, new), "[3:0]", False)

    def test_sgdc_input_slice_counts_need_an_isolated_direct_hop(self):
        body = """
logic [2:5] a, b, c, e;
always_ff @(posedge clk_a) begin a<=d; e<=a; end
always_ff @(posedge clk_b) begin b<=d; c<=COPY; end
assign y={^e,^c};
"""
        def evidence(expr, rtl=body, *args):
            rows = self.report(rtl.replace("COPY", expr), vector="[2:5]", options=("--sgdc", "design.sgdc", *args),
                               files={"design.sgdc": self.clocks})["crossings"]
            [branch] = [r for r in rows if r["rule"] == "Port_unsync" and r["dest"] == "top.b"]
            self.assertEqual(branch["category"], "VIOLATION")
            self.assertEqual([r["category"] for r in rows if r["rule"] == "Port_input"], ["CAUTION"])
            return branch.get("lane_evidence", [])

        expr = "{b[2],b[5],b[5],b[5]}"
        self.assertEqual(evidence(expr), [
            dict(source_lo=0, dest_lo=0, width=1, kind="unsafe", copies=3),
            dict(source_lo=1, dest_lo=1, width=2, kind="unsafe", copies=0),
            dict(source_lo=3, dest_lo=3, width=1, kind="chain", copies=1, witness="top.c"),
        ])
        self.assertEqual(evidence("{b[2:3],b[2:3]}"), [
            dict(source_lo=0, dest_lo=0, width=2, kind="unsafe", copies=0),
            dict(source_lo=2, dest_lo=2, width=2, kind="unsafe", copies=2),
        ])
        self.assertFalse(evidence(expr, body, "--sync-stages", "3"))
        self.assertFalse(evidence(expr, body.replace("^c", "^c ^ b[2]")))
        alias = body.replace("a, b, c, e;", "a, b, c, e; wire [2:5] link=b;")
        self.assertFalse(evidence(expr.replace("b[", "link["), alias))
        for other in ("{b[2],b[5],b[5],b[{sel,sel}]}", "{b[2],b[5],b[5],~b[5]}", "{b[2],b[5],b[5]}"):
            self.assertFalse(evidence(other))

    def test_sgdc_mixed_input_bus_reviews_each_isolated_chain(self):
        rtl = """
logic [3:0] mixed, masked, x1, x2, z1, z2;
always_ff @(posedge clk_a) begin mixed<=d; masked<=mixed & {4{sel}}; end
always_ff @(posedge clk_b) begin x1<=d; x2<=x1; z1<=d; z2<=z1; end
assign y={^masked, ^x2 ^ ^z2};
"""
        def sites(body, **options):
            return [(r["source"], r["dest"], r["category"]) for r in self.sgdc_rows(body, reset=False, **options)
                    if r["rule"] == "Bus_coherency"]

        self.assertCountEqual(sites(rtl), [("top.d[3:0]", "top.x1", "CAUTION"),
                                           ("top.d[3:0]", "top.z1", "CAUTION")])
        self.assertFalse(sites(rtl, same=True))
        self.assertFalse(sites(rtl, extended=False))
        self.assertFalse(sites(rtl.replace("mixed & {4{sel}}", "mixed")))
        self.assertFalse(sites(rtl.replace("mixed<=d", "mixed<={3'b0,d[0]}")))

    def test_sgdc_synchronizer_uses_copied_lanes_for_parallel_reset_and_skew(self):
        body = """
logic [3:0] tx,s;
always_ff @(posedge clk_a or negedge sel) if (!sel) tx<='0; else tx<=d;
always_ff @(posedge clk_b or negedge sel) if (!sel) s<='0; else s<=IN;
always_ff @(posedge clk_b or negedge sel) if (!sel) y<='0; else y<=OUT;
"""
        for first, second, parallel in (("{3'b000,tx[0]}", "{1'b0,s[0]}", False),
                                         ("tx", "{1'b0,s[2]}", False), ("tx", "s[2:1]", True)):
            with self.subTest(first=first, second=second):
                rows = self.sgdc_rows(body.replace("IN", first).replace("OUT", second))
                self.assertEqual(len([r for r in rows if r["rule"] == "Reset_release"]), 2)
                self.assertEqual(any(r["rule"] == "Reset_duplicate" for r in rows), parallel)
                self.assertEqual(any(r["rule"] in ("Ac_cdc04", "Bus_coherency") for r in rows), parallel)

    def test_sgdc_alias_between_stages_needs_an_unmodified_copy(self):
        body = """
logic [3:0] a,b,c,e;
wire [3:0] next=RHS;
always_ff @(posedge clk_a) begin a<=d; e<=a; end
always_ff @(posedge clk_b) begin b<=d; c<=next; end
assign y={^e,^c};
"""
        for expr, rule in (("b", "Port_sync"), ("~b", "Port_unsync"), ("b ^ 4'd1", "Port_unsync")):
            with self.subTest(expr=expr):
                rows = self.sgdc_rows(body.replace("RHS", expr), reset=False)
                self.assertEqual([r["rule"] for r in rows if r["dest"] == "top.b" and
                                  r["rule"] in ("Port_sync", "Port_unsync")], [rule])

    def test_sgdc_partial_second_stage_separates_uncovered_offsets(self):
        rtl = """
logic [3:0] tx,s;
always_ff @(posedge clk_a or negedge sel) if (!sel) tx<='0; else tx<=d;
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin s<='0; y<='0; end else begin s<=tx; y<=s[2:1]; end
"""
        rows = self.sgdc_rows(rtl)
        [uncovered] = [r for r in rows if r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION"]
        self.assertEqual(uncovered["sync_type"], "none")
        self.assertIn("offsets [3], [0]", uncovered["rationale"])
        [copied] = [r for r in rows if r["rule"] == "Ac_cdc04"]
        self.assertIn("top.s[2:1]", copied["rationale"])
        self.assertNotIn("condition-controlled", copied["rationale"])
        self.assertEqual(copied["sync_stages"], 2)
        self.assertFalse([r for r in self.sgdc_rows(rtl, extended=False) if "offsets" in r["rationale"]])
        for expr in ("{2'b00,tx[1:0]}", "tx ^ d"):
            self.assertFalse([r for r in self.sgdc_rows(rtl.replace("s<=tx", "s<=" + expr))
                              if "no second capture" in r["rationale"]])
        gated = self.sgdc_rows(rtl.replace("s<=tx;", "if (d[0]) s<=tx;"))
        self.assertTrue([r for r in gated if "condition-controlled" in r["rationale"]])

    def test_sgdc_input_glitch_identifies_both_drivers_before_the_chain(self):
        body = """
logic a,b,c;
wire mix = sel ^ d[0];
always_ff @(posedge clk_a) a<=sel;
always_ff @(posedge clk_b) begin b<=mix; c<=b; end
assign y={a,c};
"""
        rows = self.sgdc_rows(body, reset=False)
        [hazard] = [r for r in rows if r["rule"] == "Ac_cdc02"]
        self.assertEqual((hazard["dest"], hazard["category"]), ("top.b", "VIOLATION"))
        self.assertCountEqual(hazard["path"], ["top.sel", "top.d[0]"])
        for other in (body.replace(" ^ d[0]", ""), body.replace("c<=b;", "c<=~b;"),
                      body.replace(" ^ d[0]", " ^ 1'b1")):
            self.assertFalse([r for r in self.sgdc_rows(other, reset=False) if r["rule"] == "Ac_cdc02"])

    def test_sgdc_alias_cannot_hide_a_driver_or_early_tap(self):
        body = """
wire pad=sel;
logic a,b,c,e;
EXTRA
always_ff @(posedge clk_a) begin a<=sel; e<=a; end
always_ff @(posedge clk_b) begin b<=pad; c<=b; end
assign y={e,c};
"""
        leaf = "module peer(inout wire z, input logic drive); assign z=drive; endmodule\n"
        for binding in ("bufif1 g(pad,d[1],d[0]);", "wire w=d[0]; alias pad=w;",
                        "peer u(pad,d[0]);", "wire h=b; wire w; alias h=w;",
                        "wire h=b; peer u(h,d[0]);", "wire h=b; wire tap; buf g(tap,h);"):
            with self.subTest(binding=binding):
                rows = self.report(body.replace("EXTRA", binding), extra=leaf, options=("--sgdc", "design.sgdc"),
                                   files={"design.sgdc": self.clocks})["crossings"]
                self.assertIn("top.b", [r["dest"] for r in rows if r["rule"] == "Port_unsync"])
                self.assertNotIn("top.b", [r["dest"] for r in rows if r["rule"] == "Port_sync"])

    def test_sgdc_independent_sync_starts_and_shared_reset(self):
        body = """
logic [1:0] origin, first, last;
always_ff @(posedge clk_a or negedge sel)
    if (!sel) origin<=0; else origin<=d[1:0];
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin first<=0; last<=0; end
    else begin first<=origin; last<=first; end
assign y=last;
"""
        rows = self.sgdc_rows(body)
        [duplicate] = [r for r in rows if r["rule"] == "Reset_duplicate"]
        self.assertEqual(duplicate["source"], "top.sel")
        self.assertEqual(duplicate["path"], ["top.first"])
        self.assertEqual(duplicate["category"], "CAUTION")
        self.assertTrue([r for r in rows if r["dest"] == "top.first" and r["rule"] == "Ac_cdc04"])
        longer = body.replace("first, last;", "first, middle, last;")
        longer = longer.replace("last<=0;", "middle<=0; last<=0;")
        longer = longer.replace("last<=first;", "middle<=first; last<=middle;")
        self.assertEqual([r["path"] for r in self.sgdc_rows(longer) if r["rule"] == "Reset_duplicate"],
                         [["top.first"]])
        for args in ({"same": True}, {"extended": False}, {"reset": False}):
            self.assertFalse([c for c in self.sgdc_rows(body, **args) if c["rule"] == "Reset_duplicate"])
        # One bit that passes a shift register has one start.
        single = body.replace("logic [1:0] origin, first, last;", "logic origin; logic [1:0] last;")
        single = single.replace("first<=0; ", "").replace("first<=origin; last<=first;", "last<={last[0],origin};")
        rows = self.sgdc_rows(single.replace("d[1:0]", "d[0]").replace("y=last", "y=last[1]"))
        self.assertEqual([r["category"] for r in rows if r["dest"] == "top.last" and r["rule"] == "Ac_cdc01"], ["INFO"])
        self.assertFalse([r for r in rows if r["rule"] == "Reset_duplicate"])

    def test_sgdc_independent_parallel_reset_waivers(self):
        rtl = """
logic [1:0] p, a, x;
logic [1:0] q, b, z;
always_ff @(posedge clk_a or negedge sel)
    if (!sel) begin p<=0; q<=0; end else begin p<=d[1:0]; q<=d[3:2]; end
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin a<=0; b<=0; x<=0; z<=0; end else begin a<=p; b<=q; x<=a; z<=b; end
assign y=x^z;
"""
        def sites(rows):
            return [(r["dest"], r["category"], r["path"]) for r in rows if r["rule"] == "Reset_duplicate"]

        for scalar, vector, group in (("a", "b", "p, a, x"), ("b", "a", "q, b, z")):
            mixed = rtl.replace("logic [1:0] " + group, "logic " + group)
            mixed = mixed.replace("d[1:0]", "d[0]") if scalar == "a" else mixed.replace("d[3:2]", "d[2]")
            mixed = mixed.replace("x^z", "{2{x}}^z" if scalar == "a" else "x^{2{z}}")
            with self.subTest(scalar=scalar):
                self.assertCountEqual(sites(self.sgdc_rows(mixed)),
                                      [("top." + vector, "CAUTION", ["top." + vector]),
                                       ("top." + scalar, "CAUTION", ["top.a", "top.b"])])
        for waived in ("a", "b"):
            waiver = f"""waivers:
  - id: W1
    crossing: "top.sel -> top.{waived}"
    reason: reviewed one input bus
"""
            files = {"design.sgdc": self.clocks + "reset -name top.sel -value 0\n", "waive.yaml": waiver}
            rows = self.report(rtl, files=files, options=("--sgdc", "design.sgdc", "--waiver", "waive.yaml"))["crossings"]
            self.assertCountEqual(sites(rows), [("top." + ff, "WAIVED" if ff == waived else "CAUTION", ["top." + ff])
                                                for ff in ("a", "b")])
        self.assertEqual(sites(self.sgdc_rows(rtl.replace("z<=b", "z<=d[3:2]"))),
                         [("top.a", "CAUTION", ["top.a"])])
        self.assertFalse(sites(self.sgdc_rows(rtl, reset=False)))

    def test_sgdc_parallel_reset_on_independent_input_pairs(self):
        body = """
logic [3:0] a, b, left, right;
always_ff @(posedge clk_a or negedge sel)
    if (!sel) begin a<=0; left<=0; end else begin a<=d; left<=a; end
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin b<=0; right<=0; end else begin b<=d; right<=b; end
assign y={^left,^right};
"""
        def pairs(rtl, **opts):
            return [(r["dest_domain"], r["path"]) for r in self.sgdc_rows(rtl, **opts)
                    if r["rule"] == "Reset_duplicate"]

        a = ("clk_a", ["top.a"])
        for same in (True, False):
            self.assertCountEqual(pairs(body, same=same), [a, ("clk_b", ["top.b"])])
        for opts in ({"reset": False}, {"extended": False}):
            self.assertFalse(pairs(body, **opts))
        self.assertFalse([c for c in self.report(body)["crossings"] if c["rule"] == "Reset_duplicate"])
        self.assertEqual(pairs(body.replace("b<=d", "b<={3'b0,d[0]}")), [a])
        for expr in ("right<=d", "right<={3'b0,b[0]}", "if(d[0]) right<=b"):
            self.assertEqual(pairs(body.replace("right<=b", expr)), [a])

    def test_sgdc_isolated_input_parallel_reset(self):
        rtl = """
logic [3:0] a,x;
always_ff @(posedge clk_a or negedge sel)
    if (!sel) begin a<=0; x<=0; end else begin a<=d; x<=a; end
assign y=x[3:2];
"""
        def duplicates(body):
            sgdc = "current_design top\nclock -name top.clk_a -domain A -period 10\nreset -name top.sel -value 0\n"
            rows = self.report(body, files={"one.sgdc": sgdc}, options=("--sgdc", "one.sgdc"))["crossings"]
            self.assertEqual([r["category"] for r in rows if r["rule"] == "Reset_release"], ["INFO"])
            return [(r["category"], r["source"], r["dest"], r["path"]) for r in rows if r["rule"] == "Reset_duplicate"]

        expected = [("CAUTION", "top.sel", "top.a", ["top.a"])]
        self.assertEqual(duplicates(rtl), expected)
        # Reset skew concerns the lanes captured by x, even if the
        # module output only exposes one of those lanes or none.
        for out in ("{1'b0,x[0]}", "d[1:0]"):
            self.assertEqual(duplicates(rtl.replace("x[3:2]", out)), expected)
        for old, new in (("x[3:2]", "x[3:2]^a[3:2]"), ("x<=a", "x<={3'b0,a[0]}"),
                         ("a<=d", "a<={3'b0,d[0]}"), ("x<=a", "if(d[0]) x<=a")):
            with self.subTest(new=new):
                self.assertFalse(duplicates(rtl.replace(old, new)))

    def test_sgdc_parallel_reset_after_fixed_permutation(self):
        rtl = """
logic RANGE first, last;
always_ff @(posedge clk_a or negedge sel)
    if (!sel) begin first<=0; last<=0; end else begin first<=d; last<=COPY; end
assign y={^last, 1'b0};
"""
        for bounds, expr, parallel in (("[3:0]", "{first[1],first[3],first[0],first[2]}", True),
                                       ("[2:5]", "{first[4:5],first[2:3]}", True),
                                       ("[3:0]", "{first[0],first[0],first[0],first[0]}", False),
                                       ("[3:0]", "{first[0],first[1],first[2],first[d[1:0]]}", False)):
            with self.subTest(expr=expr):
                rows = self.sgdc_rows(rtl.replace("RANGE", bounds).replace("COPY", expr))
                self.assertEqual([r["path"] for r in rows if r["rule"] == "Reset_duplicate"],
                                 [["top.first"]] if parallel else [])
                self.assertEqual([r["dest"] for r in rows if r["rule"] == "Port_sync"],
                                 ["top.first"] if parallel else [])
                self.assertEqual([r["category"] for r in rows if r["rule"] == "Reset_release"], ["INFO"])

    def test_sgdc_reset_pair_requires_matching_sample_and_polarity(self):
        rtl = """
logic [3:0] first, last;
wire inv = ~sel;
always_ff @(posedge clk_a or negedge sel) if (!sel) first<=0; else first<=d;
always_ff @(CLK or RESET) if (ASSERTED) last<=0; else last<=first;
assign y=last[1:0];
"""
        for clk, reset, asserted, pair in (("posedge clk_a", "negedge sel", "!sel", True),
                                          ("posedge clk_a", "posedge inv", "inv", True),
                                          ("posedge clk_a", "posedge sel", "sel", False),
                                          ("posedge clk_a", "negedge inv", "!inv", False),
                                          ("negedge clk_a", "negedge sel", "!sel", False),
                                          ("posedge clk_b", "negedge sel", "!sel", False)):
            with self.subTest(clk=clk, reset=reset):
                body = rtl.replace("CLK", clk).replace("RESET", reset).replace("ASSERTED", asserted)
                rows = self.sgdc_rows(body)
                self.assertEqual([(r["source"], r["dest"], r["dest_domain"]) for r in rows
                                  if r["rule"] == "Reset_duplicate"],
                                 [("top.sel", "top.first", "clk_a")] if pair else [])
                if clk != "posedge clk_a":
                    self.assertEqual([r["category"] for r in rows if r["rule"] == "Ac_cdc01"
                                      and r["source"] == "top.first" and r["dest"] == "top.last"],
                                     ["CAUTION" if clk == "negedge clk_a" else "VIOLATION"])
                elif not pair:
                    self.assertCountEqual([r["rule"] for r in rows if r["category"] == "CAUTION"
                                           and r["dest"] == "top.last"], ["Reset_polarity", "Rdc_crossing"])

    def test_sgdc_gray_bus_keeps_encoding_evidence_and_skew_review(self):
        body = """
logic [2:0] count, g, first, last;
wire [2:0] step = count + 3'd1;
always_ff @(posedge clk_a or negedge sel)
    if (!sel) begin count<=0; g<=0; end
    else begin count<=step; g<=(step>>1)^step; end
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin first<=0; last<=0; end
    else begin first<=g; last<=first; end
assign y=last[1:0];
"""
        for reset in (True, False): # any asynchronous control gives the count its start, declared or not
            rows = self.sgdc_rows(body, reset=reset)
            self.assertCountEqual([(c["rule"], c["category"]) for c in rows
                                   if c["source"] == "top.g" and c["dest"] == "top.first"],
                                  [("Ac_cdc01", "INFO"), ("Bus_coherency", "CAUTION")])
        self.assertFalse([c for c in self.sgdc_rows(body, extended=False) if c["rule"] == "Bus_coherency"])
        for store, clear, shift, read in (("[2:0] s [2]", "'{0, 0}", "s[0]<=g; s[1]<=s[0]", "s[1]"),
                                          ("[1:0][2:0] s", "0", "s<={s[0],g}", "s[1]"),
                                          ("[5:0] s", "0", "s<={s[2:0],g}", "s[5:3]"),
                                          ("[5:0] s", "0", "if (d[0]) s<={s[2:0],g}", "s[5:3]"),
                                          ("[8:0] s", "0", "s<={s[5:0],g}", "s[8:6]^s[5:3]")):
            with self.subTest(store=store):
                rows = self.sgdc_rows(body.replace("first, last;", f"last;\nlogic {store};\nassign last={read};")
                                      .replace("first<=0; last<=0;", f"s<={clear};").replace("first<=g; last<=first;", shift + ";"))
                self.assertCountEqual([(c["rule"], c["category"]) for c in rows if c["source"] == "top.g"],
                                      [("Ac_cdc01", "INFO"), ("Bus_coherency", "CAUTION")])

        for bad in (body.replace("g<=0;", "g<=1;"), body.replace("3'd1", "3'd2")):
            self.assertTrue([c for c in self.sgdc_rows(bad) if c["source"] == "top.g" and c["rule"] == "Ac_cdc04"])

    def test_sgdc_inverted_reset_retains_the_receiving_pin(self):
        rows = self.sgdc_rows("""
logic a, b, c;
wire inv = ~sel;
always_ff @(posedge clk_a or negedge sel) if (!sel) a<=0; else a<=d[0];
always_ff @(posedge clk_b or posedge inv)
    if (inv) begin b<=0; c<=0; end else begin b<=a; c<=b; end
assign y={a,c};
""")
        self.assertCountEqual([(r["source"], r["dest_domain"]) for r in rows
                               if r["rule"] == "Reset_release" and r["category"] == "VIOLATION"],
                              [("top.sel", "clk_a"), ("top.inv", "clk_b")])

    def test_sgdc_local_release_chain_does_not_add_a_raw_domain(self):
        body = """
logic a, b, c, s, t;
always_ff @(posedge clk_a or negedge sel) if (!sel) a<=0; else a<=d[0];
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin s<=0; t<=0; end else begin s<=1; t<=s; end
always_ff @(posedge clk_b or negedge t)
    if (!t) begin b<=0; c<=0; end else begin b<=a; c<=b; end
assign y={a,c};
"""
        rows = self.sgdc_rows(body)
        self.assertFalse([r for r in rows if r["source"] == "top.sel" and r["category"] == "VIOLATION"])
        self.assertTrue([r for r in rows if r["source"] == "top.t" and r.get("sync_stages") == 2])
        short = self.sgdc_rows(body.replace("negedge t", "negedge s").replace("if (!t)", "if (!s)"))
        self.assertTrue([r for r in short if r["source"] == "top.sel" and r["category"] == "VIOLATION"])

    def test_sgdc_scalar_port_chain_tracks_isolation_and_copy(self):
        body = """
logic a, b, c, e;
always_ff @(posedge clk_a) begin a<=sel; e<=a; end
always_ff @(posedge clk_b) begin b<=sel; c<=b; end
assign y={e,c};
"""
        for rhs, out, protected in (("c<=b;", "c", True), ("if(d[0]) c<=b;", "c", False),
                                    ("c<=b ^ d[0];", "c", False), ("c<=b;", "b", False)):
            rtl = body.replace("c<=b;", rhs).replace("{e,c}", "{e," + out + "}")
            rows = self.sgdc_rows(rtl, reset=False)
            self.assertCountEqual([(r["dest"], r["rule"]) for r in rows
                                   if r["rule"] in ("Port_sync", "Port_unsync") and r["source"] == "top.sel"],
                                  [("top.a", "Port_sync"), ("top.b", "Port_sync" if protected else "Port_unsync")])
            if protected:
                self.assertFalse([r for r in rows if r["rule"] == "Port_input" and r["category"] == "CAUTION"])
        single = self.sgdc_rows(body.replace("b<=sel", "b<=d[0]"), reset=False)
        self.assertCountEqual([(r["source"], r["dest"]) for r in single if r["rule"] == "Port_sync"],
                              [("top.sel", "top.a"), ("top.d[0]", "top.b")])
        for invalid in (body.replace("b<=sel;", "b=sel;"),
                        body.replace("posedge clk_b", "posedge clk_b iff d[0]"),
                        body.replace("{e,c}", "{<<{e,b}}")):
            rows = self.sgdc_rows(invalid, reset=False)
            # c captures sel where b is assigned at once.
            self.assertTrue([r for r in rows if r["dest"] in ("top.b", "top.c") and r["rule"] == "Port_unsync"])

    def test_sgdc_constant_capture_selects_only_the_running_copy(self):
        body = """
logic a, x, b, r;
localparam bit TAKE = 1;
wire always_on = d[0];
always_ff @(posedge clk_a) begin a<=sel; x<=a; end
always_ff @(posedge clk_b) begin LOAD r<=b; end
assign y={x,r};
"""
        for load, safe in (
            ("if (1'b1) b<=sel;", True),
            ("if (TAKE) b<=sel;", True),
            ("if (always_on) b<=sel;", False),
            ("if (1'b0) b<=d[1]; else b<=sel;", True),
            ("if (d[0]) b<=sel;", False),
            ("if (1'bx) b<=d[1]; else b<=sel;", False),
            ("if (1'bz) b<=d[1]; else b<=sel;", False),
            ("if (1'b1) b=sel;", False),
            ("if (1'b1) if (d[0]) b<=sel;", False),
        ):
            with self.subTest(load=load):
                rows = self.sgdc_rows(body.replace("LOAD", load), reset=False)
                # After a blocking assignment, b is no register: r captures sel.
                self.assertEqual([(r["rule"], r["category"]) for r in rows if r["dest"] in ("top.b", "top.r")
                                  and r["source"] == "top.sel" and r["rule"] in ("Port_unsync", "Port_sync")],
                                 [("Port_sync", "INFO") if safe else ("Port_unsync", "VIOLATION")])

    def test_sgdc_constant_mux_requires_an_exact_second_copy(self):
        body = """
logic [3:0] a, x, b, r;
always_ff @(posedge clk_a) begin a<=d; x<=a; end
always_ff @(posedge clk_b) begin b<=d; r<=VALUE; end
assign y={^x,^OBSERVED};
"""
        for value, observed, safe in (
            ("1'b1 ? b : x", "r", True),
            ("1'b0 ? x : b", "r", True),
            ("sel ? b : x", "r", False),
            ("1'bx ? b : x", "r", False),
            ("1'bz ? b : x", "r", False),
            ("1'b1 ? ~b : x", "r", False),
            ("1'b1 ? b[2:0] : x", "r", False),
            ("1'b1 ? b : x", "b", False),
        ):
            with self.subTest(value=value, observed=observed):
                rtl = body.replace("VALUE", value).replace("OBSERVED", observed)
                rows = self.sgdc_rows(rtl, reset=False)
                self.assertEqual([(r["rule"], r["category"]) for r in rows if r["dest"] == "top.b"
                                  and r["source"] == "top.d[3:0]" and r["rule"] in ("Port_unsync", "Port_sync")],
                                 [("Port_sync", "INFO") if safe else ("Port_unsync", "VIOLATION")])

    def test_sgdc_guarded_or_computed_port_is_not_a_plain_chain(self):
        body = """
logic a, b, c;
always_ff @(posedge clk_a) a<=sel;
always_ff @(posedge clk_b) begin b<=sel; c<=b; end
assign y={a,c};
"""
        for expr in ("if(d[0]) b<=sel; else b<=0;", "b<=sel ^ d[0];",
                     "b<=sel; if(d[0]) b<=0;", "b<=sel; if(d[0]) c<=b; else c<=0;"):
            replace = "b<=sel; c<=b;" if "c<=" in expr else "b<=sel;"
            rows = self.sgdc_rows(body.replace(replace, expr), reset=False)
            self.assertFalse([r for r in rows if r["rule"] == "Port_sync"])
            self.assertTrue([r for r in rows if r["rule"] == "Port_unsync" and r["dest"] == "top.b"])

    def test_child_filter_bypass_depends_on_the_actual_enable(self):
        leaf = """
module sample_filter(input wire clk, active, incoming, output wire filtered);
    logic stored;
    always_ff @(posedge clk) stored <= incoming;
    assign filtered = active ? stored : incoming;
endmodule
"""
        body = """
logic tx, rx;
wire f;
always_ff @(posedge clk_a) tx <= d[0];
sample_filter dut(clk_b, ACTIVE, tx, f);
always_ff @(posedge clk_b) rx <= f;
assign y = {rx, f};
"""
        def bypass_rows(select, module=leaf, extra="", extended=False):
            rtl = body.replace("ACTIVE", select).replace("rx <= f;", "rx <= f" + extra + ";")
            rows = self.report(rtl, extra=module, extended=extended)["crossings"]
            return [r for r in rows if r["source"] == "top.tx" and r["rule"].startswith("Ac_cdc")]

        def paths(select, module=leaf, extra="", extended=False):
            return {r["dest"] for r in bypass_rows(select, module, extra, extended)
                    if r["rule"] == "Ac_cdc01" or (r["rule"] == "Ac_cdc05" and r["dest"] == "top.dut.stored")}

        for extended in (False, True):
            with self.subTest(extended=extended):
                # The selected output feeds both rx and y[0]. Only rx has a second capture.
                row, = bypass_rows("1'b1", extended=extended)
                self.assertEqual((row["dest"], row["rule"], row["category"], row["sync_type"]),
                                 ("top.dut.stored", "Ac_cdc05", "VIOLATION", "two_ff"))
                self.assertIn("top.y", row["rationale"])
                for select in ("1'b0", "1'bx", "1'bz", "sel"):
                    self.assertIn("top.rx", paths(select, extended=extended))
                self.assertIn("top.rx", paths("1'b1", extra=" ^ tx", extended=extended))
                swapped = leaf.replace("stored : incoming", "incoming : stored")
                self.assertEqual(paths("1'b0", swapped, extended=extended), {"top.dut.stored"})
                self.assertIn("top.rx", paths("1'b1", swapped, extended=extended))
                contested = leaf.replace("logic stored;", "logic stored; assign active = incoming;")
                self.assertIn("top.rx", paths("1'b1", contested, extended=extended))

        # Two instances of the same definition must use their own binding.
        pair = body.replace("ACTIVE", "1'b1").replace(
            "assign y = {rx, f};",
            "wire g; logic other; sample_filter alt(clk_b, 1'b0, tx, g); "
            "always_ff @(posedge clk_b) other <= g; assign y = {rx, other};")
        rows = self.report(pair, extra=leaf)["crossings"]
        sinks = {r["dest"] for r in rows if r["source"] == "top.tx" and r["rule"] == "Ac_cdc01"}
        self.assertIn("top.other", sinks)
        self.assertNotIn("top.rx", sinks)

    def test_sgdc_partial_bus_copy_keeps_unsafe_lanes_blocking(self):
        body = """
logic [3:0] tx, rx, n;
always_ff @(posedge clk_a or negedge sel) if (!sel) tx<=0; else tx<=d;
always_ff @(posedge clk_b or negedge sel)
    if (!sel) begin rx<=0; n<=0; end else begin rx<=tx; n<=EXPR; end
assign y=n[1:0];
"""
        for expr, low in (("rx ^ {3'b0, d[0]}", 1), ("{2'b0, d[1:0]} | rx", 2),
                          ("rx ^ {3'bx, d[0]}", None),
                          ("rx ^ d", None), ("rx + {3'b0, d[0]}", None)):
            rtl = body.replace("EXPR", expr)
            rows = self.sgdc_rows(rtl)
            bus = [r for r in rows if r["rule"] == "Bus_coherency" and r["dest"] == "top.rx"]
            self.assertEqual(bool(bus), low is not None, expr)
            evidence = [r["lane_evidence"] for r in rows if "lane_evidence" in r]
            if low is None:
                self.assertFalse(evidence)
            else:
                self.assertEqual(evidence, [[dict(source_lo=0, dest_lo=0, width=low, kind="unsafe"),
                                             dict(source_lo=low, dest_lo=low, width=4-low, kind="chain",
                                                  witness="top.n")]])
                self.assertIn(f"[3:{low}]", bus[0]["rationale"])
                self.assertTrue([r for r in rows if r["rule"] == "Reset_duplicate"])
            self.assertTrue([r for r in rows if r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION"
                             and r["dest"] == "top.rx" and r["sync_type"] == "none"], expr)
        # A constant XOR inverts a lane without introducing a second input.
        for literal, kinds in (("1", ["unsafe", "inverted", "chain", "chain"]),
                               ("101", ["unsafe", "inverted", "chain", "inverted"]),
                               ("111", ["unsafe", "inverted", "inverted", "inverted"])):
            rtl = body.replace("EXPR", "rx ^ {3'b" + literal + ", d[0]}")
            rows = self.sgdc_rows(rtl)
            crossing, = [r for r in rows if r["rule"] == "Ac_cdc01" and r["dest"] == "top.rx"]
            self.assertEqual((crossing["category"], crossing["sync_type"]), ("VIOLATION", "none"))
            self.assertEqual([b["kind"] for b in crossing["lane_evidence"] for _ in range(b["width"])], kinds)
            self.assertTrue(all(b["witness"] == "top.n" for b in crossing["lane_evidence"] if b["kind"] != "unsafe"))
            bus, = [r for r in rows if r["rule"] == "Bus_coherency" and r["dest"] == "top.rx"]
            self.assertIn("inverted", bus["rationale"])
            self.assertTrue(any(r["rule"] == "Reset_duplicate" for r in rows))
        for change in ("if(d[0]) n<=EXPR;", "n<=EXPR; n<=d;"):
            rows = self.sgdc_rows(body.replace("n<=EXPR;", change).replace("EXPR", "rx ^ {3'b0, d[0]}"))
            self.assertFalse([r for r in rows if r["rule"] == "Bus_coherency"])

        exact = body.replace("EXPR", "rx ^ {3'b0, d[0]}")
        clocks = self.clocks + "reset -name top.sel -value 0\n"
        deeper = self.report(exact, options=("--sgdc", "design.sgdc", "--sync-stages", "3"),
                             files={"design.sgdc": clocks})["crossings"]
        self.assertFalse(any("lane_evidence" in r for r in deeper))
        for original, altered in (("assign y=n", "assign y=rx"), ("rx<=tx", "rx<=tx ^ d"),
                                  ("rx<=tx", "if(d[0]) rx<=tx"), ("d[0]}", "rx[2]}"),
                                  ("d[0]}", "1'b0}"), ("n<=rx", "if(d[1]) n<=rx"),
                                  ("assign y=", "logic tap; always_ff @(posedge clk_b) tap<=rx[3]; assign y=")):
            with self.subTest(altered=altered):
                rows = self.sgdc_rows(exact.replace(original, altered))
                self.assertFalse(any("lane_evidence" in r for r in rows))

    def test_sgdc_intermediate_primitive_tap_breaks_requested_depth(self):
        body = """
logic a, b, x, z, tap, qa, qb;
always_ff @(posedge clk_a) begin a<=sel; x<=a; qa<=x; end
always_ff @(posedge clk_b) begin b<=sel; z<=b; qb<=z; end
buf(tap,z);
assign y={qa,qb};
"""
        clocks = "clock -name clk_a -domain A\nclock -name clk_b -domain B\n"
        rows = self.report(body, options=("--sgdc", "design.sgdc", "--sync-stages", "3"),
                           files={"design.sgdc": clocks})["crossings"]
        self.assertTrue([r for r in rows if r["rule"] == "Port_unsync" and r["dest"] == "top.b"])

    def test_sgdc_vector_reduction_names_the_actual_lanes(self):
        body = """
logic [2:0] tx, rx, n;
always_ff @(posedge clk_a) tx<=d[2:0];
always_ff @(posedge clk_b) begin rx<=tx; n<=rx; end
assign y={1'b0, ^n[2:1]};
"""
        for expr, expected in (("^n[2:1]", True), ("n[1]", False)):
            rows = self.sgdc_rows(body.replace("^n[2:1]", expr), reset=False)
            match = [r for r in rows if r["rule"] == "Ac_cdc03"]
            self.assertEqual(bool(match), expected)
            self.assertTrue([r for r in rows if r["rule"] == "Ac_cdc04" and r["dest"] == "top.rx"])
            if expected:
                self.assertEqual(match[0]["dest"], "top.y")
                for name in ("top.rx[1]", "top.rx[2]", "join=top.y[0]"):
                    self.assertIn(name, match[0]["rationale"])
        for store, write, read, lanes in (
            ("logic [5:0] rx", "rx<={tx, rx[5:3]}", "rx[2:1]", ("top.rx[4]", "top.rx[5]")),
            ("logic [0:5] rx", "rx<={rx[3:5], tx}", "rx[0:1]", ("top.rx[3]", "top.rx[4]")),
            ("logic [1:0][2:0] rx", "rx<={rx[0], tx}", "rx[1][2:1]", ("top.rx[0][1]", "top.rx[0][2]")),
            ("logic [2:0] rx [2]", "rx<='{tx, rx[0]}", "rx[1][2:1]", ("top.rx[0][1]", "top.rx[0][2]")),
            ("logic [5:3] rx, n", "rx<=tx; n<=rx", "n[5:4]", ("top.rx[4]", "top.rx[5]")),
            ("logic [1:0][2:0] rx; logic [2:0] n", "rx[1]<=tx; n<=rx[1]", "n[2:1]", ("top.rx[1][1]", "top.rx[1][2]")),
            ("struct packed {logic [2:0] x, z;} rx; logic [2:0] n", "rx<={tx, tx}; n<=rx.x", "n[2:1]",
             ("top.rx.x[1]", "top.rx.x[2]")),
            ("struct {logic [2:0] x, z;} rx; logic [2:0] n", "rx<='{tx, tx}; n<=rx.x", "n[2:1]",
             ("top.rx[4]", "top.rx[5]")), # counted from the end of z
        ):
            with self.subTest(store=store, write=write):
                rows = self.sgdc_rows(f"""
logic [2:0] tx;
{store};
always_ff @(posedge clk_a) tx<=d[2:0];
always_ff @(posedge clk_b) begin {write}; end
assign y={{3'b0, ^{read}}};
""", reset=False)
                [match] = [r for r in rows if r["rule"] == "Ac_cdc03"]
                self.assertEqual((sorted(match["path"][:2]), match["path"][2]), (list(lanes), "top.y"))
                for lane in lanes:
                    self.assertIn(lane + " (", match["rationale"])
        # A loop can put each bit in any place, so nothing names the lanes behind it.
        rows = self.sgdc_rows("""
logic [2:0] tx, rx, n, p;
logic [1:0][2:0] s;
always_ff @(posedge clk_a) tx<=d[2:0];
always_ff @(posedge clk_b) begin rx<=tx; n<=rx; for (int i=0; i<3; i++) p[i]<=n[2-i]; s<={s[0], p}; end
assign y={3'b0, ^s[1][2:1]};
""", reset=False)
        self.assertEqual([(r["category"], r["rule"]) for r in rows if r["rule"].startswith("Ac_")],
                         [("CAUTION", "Ac_cdc04")])

    def test_sgdc_qualifier_cannot_protect_its_own_source_bits(self):
        body = """
logic req, s, t;
logic [2:0] payload;
always_ff @(posedge clk_a) begin req<=sel; payload<=d[2:0]; end
wire grant = req & payload[0];
always_ff @(posedge clk_b) begin s<=grant; t<=s; if (t) y<=payload[SLICE]; end
"""
        # The other bits are qualified, but nothing holds them.
        for part, category, rule in (("1:0", "VIOLATION", "Ac_cdc01"), ("2:1", "CAUTION", "Ac_cdc15")):
            rows = self.sgdc_rows(body.replace("SLICE", part), reset=False)
            [data] = [r for r in rows if r["source"] == "top.payload" and r["dest"] == "top.y"]
            self.assertEqual((data["category"], data["rule"]), (category, rule))
            self.assertEqual(data["sync_type"], "none" if part == "1:0" else "mux_sync")
            self.assertEqual([r["category"] for r in rows if r["rule"] == "Ac_cdc02"],
                             ["VIOLATION", "VIOLATION"])

    def test_delayed_qualifier_uses_the_request_lane(self):
        """Only bit 0 comes from the payload clock. Bit 1 is local or from a third clock."""
        cell = """
module sync_pair(input logic clk, input logic [1:0] din, output logic [1:0] dout);
    logic [1:0] m;
    always_ff @(posedge clk) begin m<=din; dout<=m; end
endmodule
"""
        late = "s0<=req; s1<=s0; pair<=pair_d;"
        for declarations, load in (
                ("wire [1:0] pair_d={tick,s1};", late),
                ("logic [1:0] pair_d; always_comb pair_d={tick,s1};", late),
                ("sync_pair u(clk_b,{tick,req},pair);", ""),
                ("sync_pair u(clk_b,{other,req},pair);", ""),
                ("struct packed {logic busy, valid;} m_d, m; "
                 "always_comb begin m_d=m; m_d.valid=req; m_d.busy=tick; end", "m<=m_d; pair<=m;")):
            # Even a copy of req only qualifies the load. Nothing here holds the payload.
            for lane, expected in ((0, ("CAUTION", "Ac_cdc15", "mux_sync")), (1, ("VIOLATION", "Ac_cdc01", "none"))):
                shift = f"p<={{p[0],pair[{lane}]}};"
                for step, enable in ((f"en<=pair[{lane}];", "en"), (shift, "p[1]"), (shift, "p[0] && !p[1]")):
                    with self.subTest(declarations=declarations, lane=lane, enable=enable):
                        rows = self.report(f"""
logic req, other, tick, s0, s1, en;
logic [1:0] data, pair, p;
always_ff @(posedge clk_a) begin req<=d[2]; data<=d[1:0]; end
always_ff @(posedge sel) other<=d[3];
{declarations}
always_ff @(posedge clk_b) begin
    tick<=~tick; {load} {step}
    if({enable}) y<=data;
end
""", extra=cell)["crossings"]
                        [row] = [r for r in rows if r["source"] == "top.data" and r["dest"] == "top.y"]
                        self.assertEqual((row["category"], row["rule"], row["sync_type"]), expected)

    def test_qualifier_overlap_reports_packed_offsets_only_for_exact_routes(self):
        body = """
logic req, s, t;
logic [2:5] payload;
logic [6:4] bundle;
always_ff @(posedge clk_a) begin req<=sel; payload<=d; end
wire grant = req & payload[3];
always_ff @(posedge clk_b) begin s<=grant; t<=s; if(t) bundle<=payload[2:4]; end
assign y=bundle[5:4];
"""
        def evidence(rtl, *args):
            rows = self.report(rtl, options=("--sgdc", "design.sgdc", *args),
                               files={"design.sgdc": self.clocks})["crossings"]
            return [r["lane_evidence"] for r in rows if r["source"] == "top.payload" and
                    r["dest"] == "top.bundle" and "lane_evidence" in r]

        self.assertEqual(evidence(body), [[dict(source_lo=1, dest_lo=0, width=1, kind="enable", witness="top.t"),
                                           dict(source_lo=2, dest_lo=1, width=1, kind="unsafe"),
                                           dict(source_lo=3, dest_lo=2, width=1, kind="enable", witness="top.t")]])
        self.assertFalse(evidence(body, "--sync-stages", "3"))
        for before, after in (("payload[3]", "payload[d[1:0]]"),
                              ("payload[2:4]", "payload[2:4] + 3'd1"),
                              ("if(t)", "if(t) bundle<=payload[3:5]; else if(req)"),
                              ("if(t)", "if(t) bundle<=payload[3:5]; if(t)"),
                              ("t<=s;", "if(sel) t<=s;"), ("assign y=", "assign y={s,1'b0} ^ ")):
            with self.subTest(after=after):
                self.assertFalse(evidence(body.replace(before, after)))

    def test_multidomain_fanout_requires_shared_source_bits(self):
        clocks = self.clocks + "clock -name top.sel -domain C -period 14\n"
        cases = [
            ("qa[0]", "qa[1]", "", set()),
            ("qa[0]", "qa[0]", "", {"s", "x"}),
            ("qa[0]", "qa[d[3:2]]", "", {"s", "x"}),
            ("qa[0]", "qa[0]", "t<=qa[1]; v<=t;", {"s", "x"}),
            ("qa[3:2]", "qa[2:1]", "", {"s", "x"}),
            ("{qa[3],qa[0]}", "qa[2:1]", "", set()),
        ]
        for left, right, extra, marked in cases:
            with self.subTest(left=left, right=right, extra=extra):
                width = "[1:0]" if ":" in left or "," in left else ""
                body = f"""
logic [3:0] qa;
logic {width} s, q, x, r;
logic t, v;
always_ff @(posedge clk_a) qa<=d;
always_ff @(posedge clk_b) begin s<={left}; q<=s; {extra} end
always_ff @(posedge sel) begin x<={right}; r<=x; end
assign y={{^q,^r}};
"""
                rows = self.report(body, options=("--sgdc", "design.sgdc"), files={"design.sgdc": clocks})["crossings"]
                branches = {r["dest"]: r for r in rows if r["source"] == "top.qa"}
                self.assertEqual(set(branches), {"top.s", "top.x", "top.t"} if extra else {"top.s", "top.x"})
                self.assertEqual({dest for dest, r in branches.items() if "[Ac_cdc11]" in r["recommendation"]},
                                 {"top." + name for name in marked})
                if extra:
                    self.assertEqual(branches["top.t"]["rule"], "Ac_cdc04")
                elif not width:
                    self.assertEqual(branches["top.s"]["category"], "CAUTION" if marked else "INFO")

    def test_generated_parent_slices_keep_their_writer_domains(self):
        # Both writers live in the same generate scope. Declaration order
        # must not choose the clock of a packed bit declared in the parent.
        writers = ("always_ff @(posedge clk_a) q[1] <= d[1];",
                   "always_ff @(posedge clk_b) q[0] <= d[0];")
        for order in (writers, writers[::-1]):
            for bit in (0, 1):
                with self.subTest(order=order, bit=bit):
                    body = f"""
logic [1:0] q;
if (1) begin : g
  {order[0]}
  {order[1]}
end
logic sink;
always_ff @(posedge clk_b) sink <= q[{bit}];
assign y = {{sink, 1'b0}};
"""
                    rows = self.sgdc_rows(body, reset=False)
                    actual = [(r["source"], r["dest"], r["category"]) for r in rows if r["rule"] == "Ac_cdc01"]
                    self.assertEqual(actual, [("top.g.q[1]", "top.sink", "VIOLATION")] if bit else [])

    def test_element_of_instance_array_has_its_own_bits(self):
        rows = self.report("""
logic [1:0] a,b,first;
logic [9:0] other,rest;
logic [11:0] q;
always_ff @(posedge clk_a) a<=d[1:0];
always_ff @(posedge clk_b) other<={10{d[0]}};
lane into[1:0][2:0](.clk(clk_b),.d({a,other}),.q(q));
lane from[1:0][2:0](.clk(clk_a),.d({3{d}}),.q({first,rest}));
always_ff @(posedge clk_b) b<=first;
assign y=b^{^q,^rest};
""", extra="""
module lane(input logic clk, input logic [1:0] d, output logic [1:0] q);
always_ff @(posedge clk) q<=d;
endmodule
""")["crossings"]
        self.assertEqual({(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"},
                         {("top.a", "top.into[1][2].q"), ("top.from[1][2].q", "top.b")})

    def test_output_port_extension(self):
        extra = """
module child(input logic c, input logic [1:0] d, output logic SIGN [1:0] o);
DRIVE
endmodule
"""
        body = """
wire [3:0] w;
child u(clk_a, d[1:0], w);
logic b;
always_ff @(posedge clk_b) b <= d[3];
always_ff @(posedge clk_b) y[1] <= w[BIT];
assign y[0] = sel ? w[BIT] : b;
"""
        for drive in ("always_ff @(posedge c) o <= d;",
                      "logic a,z; always_ff @(posedge c) {a,z} <= d; assign o = {a,z};"):
            for signed in (True, False):
                for bit in (1, 3):
                    with self.subTest(drive=drive, signed=signed, bit=bit):
                        module = extra.replace("SIGN", "signed" if signed else "").replace("DRIVE", drive)
                        rtl = body.replace("BIT", str(bit))
                        live = signed or bit == 1
                        rows = self.report(rtl, extra=module)["crossings"]
                        for rule in ("Ac_cdc01", "Port_output"):
                            self.assertEqual(any(r["rule"] == rule for r in rows), live, rows)
                        rows = self.report(rtl, extra=module, extended=False)["crossings"]
                        self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), live, rows)

    def test_temporary_field_slice(self):
        body = """
typedef struct packed { logic [1:0] hi, lo; } pair_t;
logic [1:0] src;
always_ff @(posedge clk_b) src <= d[1:0];
always_ff @(posedge clk_a) begin
    pair_t tmp, copy;
    tmp = {d[3:2],src};
    copy = tmp;
    tmp = {src,d[3:2]};
    y <= PICK;
end
"""
        for field, live in (("copy.hi", False), ("copy.lo", True), ("tmp.hi", True), ("tmp.lo", False)):
            for extended in (True, False):
                with self.subTest(field=field, extended=extended):
                    rows = self.report(body.replace("PICK", field), extended=extended)["crossings"]
                    self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), live, rows)

    def test_temporary_input_lanes(self):
        body = """
always_ff @(posedge clk_b) y[1] <= d[1];
always_ff @(posedge clk_a) begin
    logic [3:0] tmp;
    tmp = {d[1:0],d[3:2]};
    y[0] <= tmp[BIT];
end
"""
        for bit in range(4):
            with self.subTest(bit=bit):
                rows = self.report(body.replace("BIT", str(bit)))["crossings"]
                self.assertEqual(any(r["rule"] == "Port_input" for r in rows), bit == 3)

    def test_partial_masks(self):
        body = """
logic [1:0] a,b;
always_ff @(posedge clk_a) a <= d[1:0] & 2'b10;
always_ff @(posedge clk_b) b <= d[1:0] | MASK;
assign y = (a & 2'b10) | (b & ~MASK);
"""
        for overlap in (False, True):
            with self.subTest(overlap=overlap):
                rows = self.report(body.replace("MASK", "2'b00" if overlap else "2'b10"))["crossings"]
                for rule in ("Port_input", "Port_output"):
                    self.assertEqual(any(r["rule"] == rule for r in rows), overlap, rows)

    def test_masked_source(self):
        body = """
localparam logic [1:0] HIGH = 2'b10;
logic src;
always_ff @(posedge clk_b) src <= d[0];
wire [1:0] w = {d[1],src} MASK;
always_ff @(posedge clk_a) y <= w;
"""
        for mask, live in (("& 2'b10", False), ("| 2'b01", False), ("& 2'b01", True), ("| 2'b10", True),
                           ("& HIGH", False), ("| ~HIGH", False), ("& ~HIGH", True), ("| HIGH", True)):
            with self.subTest(mask=mask):
                rows = self.report(body.replace("MASK", mask))["crossings"]
                self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), live, rows)

    def test_memory_write_excludes_read_only_case(self):
        ram = """
module ram(input logic clk, req, we, addr, data, mask, output logic q);
logic mem [2];
always_ff @(posedge clk) if (req) begin
    if (we) begin
        if (mask) mem[addr] <= data;
    end else q <= mem[addr];
end
endmodule
module reader(output logic we);
assign we = READ_WE;
endmodule
"""
        body = """
logic mode, cmd, rd, wr;
always_ff @(posedge clk_a) begin
    mode <= d[0]; cmd <= d[1]; rd <= d[2]; wr <= d[3];
end
logic req, we, addr, data;
wire read_we;
reader r(read_we);
always_comb begin
    req = 0; we = 0; addr = 0; data = 0;
    case (mode)
        0: begin req = sel; we = d[2]; addr = wr; data = d[1]; end
        default: if (cmd) begin
            req = rd; we = read_we; addr = rd; data = rd;
        end
    endcase
end
ram u(clk_b, req, we, ADDR, data, MASK, y[0]);
"""
        def sources(rows, dest):
            return {r["source"].split(".")[-1] for r in rows
                    if r["dest"] == "top.u." + dest and r["category"] == "VIOLATION"}

        for extended in (False, True):
            for read_we, addr, mask, live in (("1'b0", "addr", "sel", {"wr"}),
                                               ("1'b1", "addr", "sel", {"wr", "cmd", "rd"}),
                                               ("1'b0", "addr", "rd", {"wr", "rd"}),
                                               # The mask must be high on a write. Check both mux
                                               # orders and an independent select that can be low.
                                               ("1'b0", "sel ? addr : rd", "sel", {"wr"}),
                                               ("1'b0", "d[0] ? addr : rd", "sel", {"wr", "rd"}),
                                               ("1'b0", "sel ? rd : addr", "sel", {"rd"})):
                with self.subTest(extended=extended, read_we=read_we, addr=addr, mask=mask):
                    rows = self.report(body.replace("ADDR", addr).replace("MASK", mask),
                                       extra=ram.replace("READ_WE", read_we), extended=extended)["crossings"]
                    self.assertEqual(sources(rows, "mem"), {"mode"} | live)
                    self.assertIn("rd", sources(rows, "q"))

    def test_memory_write_follows_packed_grant(self):
        body = """
logic rd, wr, grant;
always_ff @(posedge clk_a) begin
    rd <= d[0]; wr <= d[1]; grant <= d[2];
end
typedef struct packed {logic we, addr, data;} request_t;
request_t req [2], bus;
assign req[0] = {sel, wr, d[1]};
assign req[1] = {READ_WE, rd, rd};
wire [1:0] winner = {grant,d[3]};
always_comb begin
    bus = '0;
    for (int i=0; i<2; i++) if (winner[i]) bus = req[i];
end
logic mem [2];
always_ff @(posedge clk_b) if (bus.we) mem[bus.addr] <= bus.data;
assign y = {mem[0],mem[1]};
"""
        for extended in (False, True):
            for we in ("1'b0", "1'b1", "d[2]"):
                with self.subTest(extended=extended, we=we):
                    rows = self.report(body.replace("READ_WE", we), extended=extended)["crossings"]
                    self.assertEqual({r["source"] for r in rows if r["dest"] == "top.mem" and r["category"] == "VIOLATION"},
                                     {"top.wr", "top.grant"} | (set() if we == "1'b0" else {"top.rd"}))

    def test_memory_write_with_two_possible_clients(self):
        body = """
logic rd, wr, flash, mode;
always_ff @(posedge clk_a) begin
    rd <= d[0]; wr <= d[1]; flash <= d[2]; mode <= d[3];
end
typedef struct packed {logic we, addr;} request_t;
request_t rows [2], bus;
assign rows[0] = {sel, wr};
assign rows[1] = {READ_WE, rd};
always_comb begin
    bus = '0;
    for (int i=0; i<2; i++) if (d[i]) bus = rows[i];
end
logic we, addr, req;
always_comb begin
    we = 0; addr = 0; req = 0;
    case (mode)
        0: begin req = d[2]; we = bus.we; addr = bus.addr; end
        default: begin req = d[3]; we = FLASH_WE; addr = flash; end
    endcase
end
logic mem [2];
always_ff @(posedge clk_b) if (GUARD) mem[addr] <= DATA;
assign y = {mem[0],mem[1]};
"""
        for extended in (False, True):
            for we, flash, data, live in (("1'b0", "1", "sel", False), ("1'b1", "1", "sel", True),
                                          ("1'b0", "1", "rd", True), ("1'b0", "1", "bus.addr", True),
                                          ("1'b0", "0", "sel", False)):
                rtl = body.replace("READ_WE", we).replace("FLASH_WE", flash).replace("DATA", data)
                expected = {"top.wr", "top.mode"} | ({"top.rd"} if live else set())
                if flash == "1":
                    expected.add("top.flash")
                for guard in ("req && we", "we && req"):
                    with self.subTest(extended=extended, we=we, flash=flash, data=data, guard=guard):
                        rows = self.report(rtl.replace("GUARD", guard), extended=extended)["crossings"]
                        self.assertEqual({r["source"] for r in rows if r["dest"] == "top.mem"
                                          and r["category"] == "VIOLATION"}, expected)

    def test_memory_write_last_case_arm_survives_search_limit(self):
        body = """
logic rd, wr, last, we, addr;
always_ff @(posedge clk_a) begin rd <= d[0]; wr <= d[1]; last <= d[2]; end
always_comb begin
    we = 0; addr = 0;
    case (d)
        ARMS
        default: addr = rd;
    endcase
end
logic mem [2];
always_ff @(posedge clk_b) if (we) mem[addr] <= d[0];
assign y = {mem[0],mem[1]};
"""
        for count in (8, 9):
            arms = [f"{i}: begin we = sel; addr = wr; end" for i in range(count - 1)]
            arms.append(f"{count - 1}: begin we = sel; addr = last; end")
            rows = self.report(body.replace("ARMS", "\n".join(arms)))["crossings"]
            sources = {r["source"] for r in rows if r["dest"] == "top.mem" and r["category"] == "VIOLATION"}
            self.assertTrue({"top.wr", "top.last"} <= sources, sources)
            if count == 8:
                self.assertNotIn("top.rd", sources)

    def test_memory_write_retains_earlier_loop_value(self):
        # An earlier read-only request can supply data while the final
        # request supplies the write enable and address.
        body = """
logic rd, wr;
always_ff @(posedge clk_a) begin rd <= d[0]; wr <= d[1]; end
logic [1:0] bus, rows [2];
assign rows[0] = {1'b0, rd};
assign rows[1] = {sel, wr};
logic flag;
always_comb begin
    bus = '0; flag = '0;
    for (int i=0; i<2; i++) if (d[i]) begin
        bus = rows[i];
        EARLY
    end
    FINAL
end
logic mem [2];
always_ff @(posedge clk_b) if (bus[1]) mem[bus[0]] <= flag;
assign y = {mem[0],mem[1]};
"""
        for extended in (False, True):
            for early, final, live in (("if (i==0) flag = bus[0];", "", True), ("", "flag = bus[0];", False)):
                with self.subTest(extended=extended, early=early):
                    rows = self.report(body.replace("EARLY", early).replace("FINAL", final),
                                       extended=extended)["crossings"]
                    self.assertEqual({r["source"] for r in rows if r["dest"] == "top.mem" and r["category"] == "VIOLATION"},
                                     {"top.wr"} | ({"top.rd"} if live else set()))

    def test_memory_write_with_prefix_arbiter(self):
        # The prefix loop revisits the same vector during bit tracing.
        body = """
logic rd, wr, request;
always_ff @(posedge clk_a) begin
    rd <= d[0]; wr <= d[1]; request <= d[2];
end
wire [1:0] requests = {request, d[3]};
logic [1:0] prefix;
always_comb begin
    prefix[0] = requests[0];
    for (int i=1; i<2; i++) prefix[i] = prefix[i-1] | requests[i];
end
wire [1:0] winner = prefix ^ {prefix[0], 1'b0};
logic [1:0] packets [2], bus;
assign packets[0] = {sel, wr};
assign packets[1] = {1'b0, rd};
always_comb begin
    bus = '0;
    for (int i=0; i<2; i++) if (winner[i]) bus = packets[i];
end
logic mem [2];
always_ff @(posedge clk_b) begin
    if (bus[1]) mem[bus[0]] <= d[1];
    EXTRA
end
assign y = {mem[0],mem[1]};
"""
        for extended in (False, True):
            for extra in ("", "if (sel) mem[sel] <= rd;"):
                with self.subTest(extended=extended, extra=extra):
                    rows = self.report(body.replace("EXTRA", extra), extended=extended)["crossings"]
                    sources = {r["source"] for r in rows if r["dest"].startswith("top.mem")
                               and r["category"] == "VIOLATION"}
                    self.assertEqual(sources, {"top.wr", "top.request"} | ({"top.rd"} if extra else set()))

    def test_memory_write_guard_and_address(self):
        body = """
logic s, q;
always_ff @(posedge clk_a) s <= d[0];
logic mem [2];
wire addr = sel ? d[1] : s;
always_ff @(posedge clk_b) if (sel || s) begin
    if (WE) mem[addr] <= DATA;
    else q <= mem[addr];
end
assign y = {q, mem[1]};
"""
        for extended in (False, True):
            for we, data, live in (("sel", "d[2]", False), ("!sel", "d[2]", True),
                                   ("d[1]", "d[2]", True), ("sel", "s", True)):
                with self.subTest(extended=extended, we=we, data=data):
                    rows = self.report(body.replace("WE", we).replace("DATA", data),
                                       extended=extended)["crossings"]
                    self.assertEqual({r["dest"] for r in rows if r["source"] == "top.s"},
                                     {"top.q"} | ({"top.mem"} if live else set()))

    def test_masked_read_cannot_hide_live_memory_data(self):
        for decl in ("logic [3:0] mem [2];", "logic [1:0][3:0] mem;"):
            for data in ("mem[1][3]", "mem[sel][3]", "1'b0"):
                for extended in (False, True):
                    with self.subTest(decl=decl, data=data, extended=extended):
                        rows = self.report(f"""
{decl}
always_ff @(posedge clk_a) mem[sel] <= d;
wire unused_bit = mem[0][0] & 1'b0;
always_ff @(posedge clk_b) y[0] <= {data} | unused_bit;
""", extended=extended)["crossings"]
                        self.assertEqual(any(r["rule"] == "Ac_cdc01" for r in rows), data != "1'b0", rows)

    def test_input_shared_bit(self):
        body = """
always_ff @(posedge clk_a) y[0] <= d[2];
always_ff @(posedge clk_b) y[1] <= d[2];
"""
        self.assertFalse(self.report(body, extended=False)["crossings"])
        cases = self.report(body)["crossings"]
        self.assertEqual([(r["source"], r["category"]) for r in cases if r["rule"] == "Port_input"],
                         [("top.d[2]", "CAUTION")])
        self.assertNotIn("Port_output", {r["rule"] for r in cases})

    def test_output_drivers(self):
        rows = self.report("""
logic a,b;
always_ff @(posedge clk_a) a <= d[1];
always_ff @(posedge clk_b) b <= d[2];
assign y = {a,sel ? a : b};
""")["crossings"]
        self.assertEqual([(r["dest"], r["path"]) for r in rows if r["rule"] == "Port_output"],
                         [("top.y[0]", ["top.a", "top.b"])])

    def test_flattened_fields_and_port_directions(self):
        extra = """
typedef struct packed {logic [1:0] a,b;} pair_t;
module leaf(input logic c, input pair_t v, output logic o);
always_ff @(posedge c) o <= v.a[0];
endmodule
"""
        body = """
pair_t p;
assign p = d;
leaf u(clk_a, p, y[0]);
always_ff @(posedge clk_b) y[1] <= d[2];
"""
        for all_checks in (False, True):
            rows = self.report(body, extra=extra, all_checks=all_checks)["crossings"]
            self.assertEqual([r["source"] for r in rows if r["rule"] == "Port_input"], ["top.d[2]"])
        for change in (body.replace("d[2]", "d[1]"), body.replace("clk_b", "clk_a")):
            rows = self.report(change, extra=extra)["crossings"]
            self.assertFalse([r for r in rows if r["rule"].startswith("Port_")])

    def test_comb_control_and_last_stage(self):
        body = """
logic a, b;
always_ff @(posedge clk_a) if (sel) a <= d[0];
always_ff @(posedge clk_b) if (sel) b <= a;
assign y = {b,a};
"""
        rows = self.report(body)["crossings"]
        self.assertEqual([r["source"] for r in rows if r["rule"].startswith("Port_")], ["top.sel"])

    def test_clocked_reset_is_not_an_input_data_path(self):
        rows = self.report("""
wire rst_n = sel;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) y[0] <= 0; else y[0] <= d[0];
always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) y[1] <= 0; else y[1] <= d[1];
""")["crossings"]
        self.assertFalse([r for r in rows if r["rule"].startswith("Port_")])

    def test_scope_matrix(self):
        body = """
wire rst_n = sel;
always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) y[0] <= 0; else y[0] <= d[0];
always_ff @(posedge clk_b) y[1] <= y[0];
"""
        self.assertNotIn("structural", self.report(body, extended=False))
        scope = self.report(body)["structural"]
        self.assertEqual(scope["flops"], 2)
        self.assertEqual(scope["clock_matrix"], [{"from": "clk_a", "to": "clk_b", "edges": 1}])
        self.assertEqual(scope["reset_matrix"], [{"from": "top.rst_n", "to": "", "edges": 1}])
        self.assertEqual({(c["source"], c["origin"]) for c in scope["clocks"]},
                         {("clk_a", "inferred"), ("clk_b", "inferred")})
        self.assertEqual({p["port"] for p in scope["ports"] if p["domains"] == ["clk_a"]},
                         {"top.d"})
        self.assertEqual(scope["reset_clocks"], [{"reset": "top.rst_n", "clock": "clk_a",
                                                  "async": True, "flops": 1}])

    def test_constraints_and_cell_registry(self):
        body = """
always_ff @(posedge clk_a) y[0] <= d[0];
always_ff @(posedge clk_b) y[1] <= y[0];
"""
        clocks = """create_clock -name A -period 10 [get_ports clk_a]
create_clock -name B -period 12 [get_ports clk_b]
"""
        sdc = clocks + """set_false_path -from [get_clocks A] -to [get_clocks B]
set_false_path -from [get_clocks B] -to [get_clocks A]
"""
        report = self.report(body, files={"timing.sdc": sdc, "cells.yml": "sync_cells: [not_here]\n"},
                             options=["--sdc", "timing.sdc", "--cdc-config", "cells.yml"])
        cases = [r for r in report["crossings"] if r["rule"].startswith("Setup_")]
        self.assertEqual({(r["rule"], r["source"]) for r in cases},
                         {("Setup_false_path", "B"), ("Setup_cell", "not_here")})
        self.assertTrue(all(r["category"] == "INFO" for r in cases))
        self.assertEqual({c["origin"] for c in report["structural"]["clocks"]}, {"sdc"})

    def test_invalid_clock_graph(self):
        sdc = """create_generated_clock -name A -source [get_ports clk_b] -divide_by 2 [get_ports clk_a]
create_generated_clock -name B -source [get_ports clk_a] -divide_by 2 [get_ports clk_b]
"""
        body = "always_ff @(posedge clk_a) y <= d[1:0];"
        report = self.report(body, files={"clock.sdc": sdc}, options=["--sdc", "clock.sdc"])
        self.assertTrue(any("cyclic" in r["rationale"] and r["category"] == "CAUTION"
                            for r in report["crossings"] if r["rule"] == "Setup_clock"))

    def test_conflicting_periods_and_yaml(self):
        body = "always_ff @(posedge clk_a) y <= d[1:0];"
        yaml = """clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 200MHz
"""
        sdc = "create_clock -period 10 [get_ports clk_a]\n"
        report = self.report(body, files={"clock.sdc": sdc, "clock.yaml": yaml},
                             options=["--sdc", "clock.sdc", "--clock-yaml", "clock.yaml"])
        self.assertTrue(any("period" in r["rationale"] and r["category"] == "CAUTION"
                            for r in report["crossings"] if r["rule"] == "Setup_clock"))

    def test_unresolved_instance(self):
        report = self.report("absent u(.d(d), .q(y));", options=["--ignore-unknown-modules"])
        cells = [r for r in report["crossings"] if r["rule"] == "Setup_blackbox"]
        self.assertEqual([r["source"] for r in cells], ["top.u"])

    def test_declared_port_indices(self):
        for vector, select in (("[0:3]", "[0]"), ("[7:4]", "[6]")):
            case = f"""
always_ff @(posedge clk_a) y[0] <= d{select};
always_ff @(posedge clk_b) y[1] <= d{select};
"""
            rows = self.report(case, vector=vector)["crossings"]
            self.assertEqual([r["source"] for r in rows if r["rule"] == "Port_input"], ["top.d" + select])

    def test_limited_walk_is_visible(self):
        rows = self.report("""
wire a,b; assign a = sel ? d[0] : b;
assign b = a;
always_ff @(posedge clk_a) y[0] <= b;
always_ff @(posedge clk_b) y[1] <= d[0];
""")["crossings"]
        self.assertTrue(any(r["rule"] == "Setup_trace" and "top.y[0]" in r["path"] for r in rows))

    def test_alias_and_mode_settings(self):
        case = """
logic a,b;
always_ff @(posedge clk_a) a <= d[0];
always_ff @(posedge clk_b) b <= d[1];
assign y = {a,1'b0 ? b : a};
"""
        rows = self.report(case)["crossings"]
        self.assertFalse([r for r in rows if r["rule"] == "Port_output"])
        yaml = """clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 200MHz
      - signal: absent_clk
        frequency: 100MHz
"""
        report = self.report(case, files={"clocks.yml": yaml}, options=["--clock-yaml", "clocks.yml"])
        self.assertTrue(any(c["origin"] == "yaml" and c["source"] == "clk_a" and c["period_ns"] == 5
                            for c in report["structural"]["clocks"]))
        self.assertEqual([r["source"] for r in report["crossings"] if r["rule"] == "Setup_clock"],
                         ["absent_clk"])

    def test_folded_paths_do_not_create_rdc_or_port_overlap(self):
        body = """
wire rst_a_n = d[2], rst_b_n = d[3];
logic src;
always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) src <= 0; else src <= d[0];
always_ff @(posedge clk_a or negedge rst_b_n) if (!rst_b_n) y[0] <= 0; else y[0] <= EXPR;
always_ff @(posedge clk_b) y[1] <= sel;
"""
        for expr in ("1'b0 ? src : d[1]", "src & 1'b0", "1'b1 | src", "sel & 1'b0"):
            for alias in (True, False):
                with self.subTest(expr=expr, alias=alias):
                    case = body.replace("EXPR", "net_d" if alias else expr)
                    if alias:
                        case = case.replace("logic src;", f"logic src; wire net_d = {expr};")
                    rows = self.report(case)["crossings"]
                    self.assertFalse([r["rule"] for r in rows if r["rule"] in ("Rdc_crossing", "Port_input")])
        for expr in ("1'b1 ? src : d[1]", "src & 1'b1", "src | 1'b0", "src ^ 1'b1"):
            rows = self.report(body.replace("EXPR", expr))["crossings"]
            self.assertIn("Rdc_crossing", [r["rule"] for r in rows])

    def test_rdc_inventory_uses_effective_resets_before_waivers(self):
        case = """
wire rst_a_n = sel;
wire rst_b_n = d[3];
wire rst_local = !rst_b_n;
logic src;
always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) src <= 0; else src <= d[0];
always_ff @(posedge clk_a or negedge rst_b_n) if (!rst_b_n) y[0] <= 0; else y[0] <= src;
always_ff @(posedge clk_a or posedge rst_local) if (rst_local) y[1] <= 0; else y[1] <= src;
"""
        waiver = """waivers:
  - id: R1
    crossing: "top.src -> top.y[1]"
    reason: held during boot
"""
        report = self.report(case, files={"review.yaml": waiver}, options=["--waiver", "review.yaml"])
        self.assertEqual(sorted(r["category"] for r in report["crossings"] if r["rule"] == "Rdc_crossing"),
                         ["CAUTION", "WAIVED"])
        self.assertEqual(report["structural"]["rdc_matrix"],
                         [{"from": "top.sel (active low)", "to": "top.d[3] (active low)", "edges": 2}])

    def test_hierarchy_fold_keeps_live_aliases(self):
        extra = """
module select_child(input logic v, s, output logic out);
assign out = (1'b0 ? s : v) ^ OTHER;
endmodule
"""
        case = """
wire rst_a_n = d[2], rst_b_n = d[3];
logic src;
wire mixed;
always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) src <= 0; else src <= d[0];
select_child u(sel, src, mixed);
always_ff @(posedge clk_a or negedge rst_b_n) if (!rst_b_n) y[0] <= 0; else y[0] <= mixed;
always_ff @(posedge clk_b) y[1] <= mixed;
"""
        for other in ("s", "1'b0"):
            with self.subTest(other=other):
                rows = self.report(case, extra=extra.replace("OTHER", other))["crossings"]
                self.assertEqual({r["rule"] for r in rows if r["source"] == "top.src"},
                                 {"Rdc_crossing", "Ac_cdc01"} if other == "s" else set())
                self.assertIn("Port_input", {r["rule"] for r in rows if r["source"] == "top.sel"})


if __name__ == "__main__":
    unittest.main()
