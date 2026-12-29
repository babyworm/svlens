"""Keep independent continuous drivers distinct from data dependencies."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
RTL = (Path(__file__).parent / "conn/paired/drivers.sv").read_text()
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench"))
from conn_arrays.sweep import nested_drivers

GUARDED = """module tx(input wire clk, rst_n, sel, input wire [3:0] d,
          output logic [3:0] alt, decoder, status, choice, output logic tag);
    always_comb begin
        alt = ~d;
        if (sel) alt = d;
    end
    always_comb begin
        decoder = d;
        case (sel)
            1'b1: decoder = ~d;
        endcase
    end
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin status <= 0; tag <= 0; end
        else begin status <= d; if (sel) tag <= d[0]; end
    end
    always_ff @(posedge clk) case (sel)
        1'b1: choice <= d;
        default: choice <= ~d;
    endcase
endmodule
module top(input wire clk, rst_n, sel, input wire [3:0] a, b,
           output wire [3:0] alt, decoder, status, choice, output wire tag_a, tag_b);
    tx left(clk, rst_n, sel, a, alt, decoder, status, choice, tag_a);
    tx right(clk, rst_n, sel, b, alt, decoder, status, choice, tag_b);
endmodule
"""


GUARDED_SELECT = """module tx(input wire sel, input wire [3:0] d, output logic [3:0] q);
    always_comb if (sel) q[3:0] = d; else q[3:0] = ~d;
endmodule
module top(input wire clk, sel, input wire [3:0] a, b, output wire [0:5] shared);
    tx left(sel, a, shared[0:3]), right(sel, b, shared[2:5]);
endmodule
"""


GUARDED_WIRE = """module tx(input wire sel, input wire [3:0] d, output logic [3:0] q);
    wire [3:0] inverted = ~d;
    always_comb if (sel) q = d; else q = inverted;
endmodule
module top(input wire clk, sel, input wire [3:0] a, b, output wire [0:5] shared);
    tx left(sel, a, shared[0:3]), right(sel, b, shared[2:5]);
endmodule
"""


class Drivers(unittest.TestCase):
    def test_packed_wire_overlap(self):
        fixture = Path(__file__).resolve().parents[1] / "bench/conn_multidriver"
        rtl = (fixture / "packed.sv").read_text()
        labels = json.loads((fixture / "labels.json").read_text())
        expected = {f"top.{name}": [span] for name, span in labels.items() if span}
        for combined in (False, True):
            with self.subTest(combined=combined):
                issues = self.check(rtl, expected, combined=combined)
                self.check(rtl, {}, disabled=True, combined=combined)
                for issue in issues:
                    if issue["type"] != "MULTIPLE_DRIVERS":
                        continue
                    name = issue["port"].split(".")[-1]
                    low, high = labels[name]
                    self.assertIn(f"bit offsets [{high}:{low}]", issue["detail"])
                    sites = issue["driver_sites"]
                    self.assertEqual(len(sites), 2, name)
                    self.assertEqual(max(s["low"] for s in sites), low, name)
                    self.assertEqual(min(s["high"] for s in sites), high, name)
                    for site in sites:
                        line = rtl.splitlines()[site["line"] - 1]
                        self.assertTrue(line[site["column"] - 1:].startswith(name), site)
                    if name == "generated":
                        self.assertEqual({s["port"] for s in sites},
                                         {"top.gen[0].u.q", "top.gen[1].u.q"})

    def test_unpacked_word_overlap_uses_the_driver_storage_offset(self):
        fixture = Path(__file__).resolve().parents[1] / "bench/conn_arrays"
        rtl = (fixture / "arrays.sv").read_text()
        labels = json.loads((fixture / "labels.json").read_text())["drivers"]
        expected = {f"top.{name}": [row["overlap"]] for name, row in labels.items() if row["overlap"]}
        for combined in (False, True):
            with self.subTest(combined=combined):
                issues = self.check(rtl, expected, combined=combined)
                self.check(rtl, {}, disabled=True, combined=combined)
                for issue in issues:
                    if issue["type"] != "MULTIPLE_DRIVERS":
                        continue
                    name = issue["port"].split(".")[-1]
                    low, high = labels[name]["overlap"]
                    sites = issue["driver_sites"]
                    self.assertEqual(len(sites), 2, name)
                    self.assertEqual([max(s["low"] for s in sites), min(s["high"] for s in sites)], [low, high])
                    for site in sites:
                        line = rtl.splitlines()[site["line"] - 1]
                        self.assertTrue(line[site["column"] - 1:].startswith(labels[name]["element"]), site)
                    if name == "block":
                        self.assertEqual({s["port"] for s in sites},
                                         {"top.writers[0].u.q", "top.writers[1].u.q"})

    def test_nested_word_drivers_cover_all_offsets_and_keep_independent_banks(self):
        rtl, hits = nested_drivers()
        self.assertEqual(len(hits), 2304)
        self.check(rtl, hits)

    def test_large_packed_struct_fields(self):
        # Above the per-bit mapping budget, offsets must still be relative
        # to the whole record. The fields have identical local indices.
        rtl = """typedef struct packed {
            logic [2048:0] upper;
            logic [2048:0] lower;
        } wide_t;
        module top(input wire [2048:0] a, b);
            wire wide_t bus;
            assign bus.upper = a;
            assign bus.lower = b;
        endmodule"""
        self.check(rtl, {})
        self.check(rtl.replace("bus.lower", "bus.upper"), {"top.bus": [(2049, 4097)]})

    def test_guarded_wire(self):
        rtl = GUARDED_WIRE
        for combined in (False, True):
            self.check(rtl, {"top.shared": [(2, 3)]}, combined=combined)
        for replacement in (
            "wire [3:0] inverted = sel ? ~d : 'z;",
            "wire [3:0] inverted = 'x;",
            "wire [3:0] #1 inverted = ~d;",
            "wire [3:0] inverted; assign inverted[2:0] = ~d[2:0];",
            "wire [3:0] inverted = ~d; assign inverted[0] = 1'bz;",
            "wire [3:0] inverted = ~d; wire [3:0] other; alias inverted = other;",
            "wire [3:0] other = ~d; wire [3:0] inverted = other;",
            "wire [3:0] inverted = {4{d[sel]}};",
            "wire [3:0] inverted = ~d; wire tap = inverted[1];",
            "wire [3:0] inverted = ~d; bufif1 (inverted[0], d[0], sel);",
        ):
            with self.subTest(replacement=replacement):
                self.check(rtl.replace("wire [3:0] inverted = ~d;", replacement), {})
        self.check(rtl.replace("b, shared[2:5]", "4'bz, shared[2:5]"), {})
        self.check(rtl.replace("    tx left", "    assign left.inverted[0] = 1'bz;\n    tx left"), {})
        extra = "module extra(output wire q); assign q = 1'bz; endmodule\n"
        self.check(extra + rtl.replace("    always_comb", "    extra u(inverted[0]);\n    always_comb"), {})

    def test_guarded_select(self):
        rtl = GUARDED_SELECT
        for combined in (False, True):
            self.check(rtl, {"top.shared": [(2, 3)]}, combined=combined)
        self.check(rtl.replace("[3:0] q", "[1:4] q").replace("q[3:0]", "q[1:4]"),
                   {"top.shared": [(2, 3)]})
        for replacement in ("q[2:0] = d[2:0];", "q[sel] = d[0];", "q[3:0] = 'z;"):
            with self.subTest(replacement=replacement):
                self.check(rtl.replace("q[3:0] = d;", replacement), {})
        self.check(rtl.replace("b, shared[2:5]", "b, "), {})

    def test_complete_guarded_outputs(self):
        expected = {"top." + signal: [(0, 3)] for signal in ("alt", "decoder", "status", "choice")}
        for combined in (False, True):
            self.check(GUARDED, expected, combined=combined)
            self.check(GUARDED, {}, disabled=True, combined=combined)
        self.check(GUARDED.replace("b, alt, decoder, status, choice, tag_b", "b, , , , , tag_b"), {})
        for old, new, skipped in (
            ("alt = ~d;", "", "alt"),
            ("if (sel) alt = d;", "if (sel) alt = 'z;", "alt"),
            ("1'b1: decoder = ~d;", "1'b1: decoder = 'x;", "decoder"),
            ("status <= d;", "if (sel) status <= d;", "status"),
            ("default: choice <= ~d;", "", "choice"),
            ("default: choice <= ~d;", "default: choice <= 'z;", "choice"),
        ):
            with self.subTest(change=old, replacement=new):
                self.check(GUARDED.replace(old, new), {k: v for k, v in expected.items() if k != "top." + skipped})

    def test_clocked_case_input_gap(self):
        # A clocked case proves a conflict only. Preserve input-gap severity.
        gap = GUARDED.split("module top")[0] + """
            module sink(input wire [7:0] data, output wire y); assign y = ^data; endmodule
            module top(input wire clk, rst_n, sel, input wire [3:0] d, output wire y);
              wire [7:0] bus;
              tx leaf(clk, rst_n, sel, d, , , , bus[3:0], );
              sink s(bus, y);
            endmodule"""
        rows = self.check(gap, {}, warn_partial=True)
        self.assertEqual([(i["port"], i["severity"]) for i in rows if i["type"] == "UNDRIVEN_INPUT"],
                         [("top.s.data", "ERROR")])

    def test_reset_driven_registers(self):
        rtl = (Path(__file__).parent / "conn/paired/guarded_registers.sv").read_text()
        for combined in (False, True):
            self.check(rtl, {"top.shared": [(0, 3)]}, combined=combined)
            self.check(rtl, {}, combined=combined, disabled=True)
        self.check(rtl.replace("b, shared", "b, "), {})
        for update in ("", "else q <= 'z;", "else q <= 'x;", "else begin q <= d; q <= 'z; end"):
            with self.subTest(update=update):
                self.check(rtl.replace("else q <= d;", update), {})
        self.check(rtl.replace("b, shared", "4'bz, shared"), {})

    def test_combinational_mux_overlap(self):
        rtl = (Path(__file__).parent / "conn/paired/guarded_muxes.sv").read_text()
        for combined in (False, True):
            self.check(rtl, {"top.clash": [(2, 3)]}, combined=combined)
        for update in ("", "else q = 'z;", "else q = 'x;", "else begin q = ~d; q = 'z; end"):
            with self.subTest(update=update):
                self.check(rtl.replace("else q = ~d;", update), {})
        self.check(rtl.replace("b, clash[5:2]", "4'bz, clash[5:2]"), {})

        # A conflict proof must not change the grade of a separate input gap.
        gap = rtl.split("module top")[0] + """
            module sink(input wire [7:0] data, output wire y); assign y = ^data; endmodule
            module top(input wire clk, sel, input wire [3:0] a, output wire q);
              wire [7:0] x;
              mux4 m(sel, a, x[3:0]);
              sink v(x, q);
            endmodule"""
        issue, = self.check(gap, {}, warn_partial=True)
        self.assertEqual((issue["type"], issue["port"], issue["severity"]), ("UNDRIVEN_INPUT", "top.v.data", "ERROR"))

    def test_wrapped_case_drivers(self):
        rtl = (Path(__file__).parent / "conn/paired/guarded_cases.sv").read_text()
        for combined in (False, True):
            self.check(rtl, {"top.clash": [(2, 3)]}, combined=combined)
        for default in ("", "default: q = 'z;", "default: q = 'x;", "default: if (sel[0]) q = d;"):
            with self.subTest(default=default):
                self.check(rtl.replace("default: q = ~d;", default), {})
        self.check(rtl.replace("q = 4'd0;", "q = 4'bz;"), {})
        self.check(rtl.replace("b, clash[4:7]", "4'bz, clash[4:7]"), {})
        self.check(rtl.replace("b, clash[4:7]", "b, "), {})

    def test_ignore_nc_only_excludes_ports(self):
        rtl = """module tx(input wire a, b, output wire unused);
            assign unused = a;
            assign unused = b;
        endmodule
        module top(input wire clk, a, b, output wire q);
            wire unused, sink;
            assign unused = a;
            assign unused = b;
            assign q = unused;
            tx child(a, b, sink);
        endmodule"""
        for combined in (False, True):
            self.check(rtl, {"top.child.unused": [(0, 0)], "top.unused": [(0, 0)]}, combined=combined)
            self.check(rtl, {"top.unused": [(0, 0)]}, combined=combined, ignore_nc=True)

    def test_forwarded_high_impedance(self):
        rtl = """module tx(input wire i, output wire o);
            assign o = i;
        endmodule
        module wrap(input wire d, output wire q);
            tx inner(d, q);
        endmodule
        module top(input wire a, b, en, output wire q);
            wire parked = en ? 1'bz : b;
            tx x(a, q);
            wrap y(DATA, q);
        endmodule"""
        for data in ("1'bz", "en ? 1'bz : b", "parked", ""):
            with self.subTest(data=data):
                self.check(rtl.replace("DATA", data), {})
        for data in ("b", "1'b1", "en ? b : a"):
            with self.subTest(data=data):
                self.check(rtl.replace("DATA", data), {"top.q": [(0, 0)]})

    def test_variable_output_drivers(self):
        rtl = (Path(__file__).parent / "conn/paired/driven_variables.sv").read_text()
        # [2:11] declares offset zero on the right. Two independent W415
        # ranges on that wire are reported together, with a single risk.
        expected = {"top.comb": [(0, 0)], "top.regout": [(0, 0)], "top.mask": [(0, 0)],
                    "top.lanes": [(1, 2), (8, 9)]}
        for combined in (False, True):
            self.check(rtl, expected, combined=combined)
        # An unassigned output cannot contribute another known driver.
        idle = rtl.replace("always_ff @(posedge clk) y <= v;", "").replace("assign y = v;", "")
        self.check(idle, {k: v for k, v in expected.items() if k in ("top.lanes", "top.mask")})

    def test_named_high_impedance(self):
        rtl = """module top(input wire a, b, en, output wire q, z);
            localparam logic OFF=1'bz;
            assign q = en ? a : OFF;
            assign q = en ? OFF : b;
            wire u = en ? a : 1'bz;
            wire v = en ? 1'bz : b;
            assign z = u;
            assign z = v;
        endmodule"""
        self.check(rtl, {})

    def test_child_slices(self):
        for slices, expected in (("assign y[1:0] = v[1:0];", [(0, 3)]), ("", [(2, 3)])):
            rtl = """module tx(input wire [3:0] v, output wire [3:0] y);
                assign y[3:2] = v[3:2];
                LOWER
            endmodule
            module top(input wire [3:0] a, b, output wire [3:0] q);
                tx first(a,q), second(b,q);
            endmodule""".replace("LOWER", slices)
            self.check(rtl, {"top.q": expected})

    def check(self, rtl, expected, *, combined=False, disabled=False, ignore_nc=False, warn_partial=False):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "design.sv").write_text(rtl)
            Path(tmp, "clocks.sgdc").write_text(
                "current_design top\nclock -name top.clk -period 8 -edge {0 4} -domain SRC\n")
            cmd = [BINARY, "all" if combined else "conn", "--top", "top", "design.sv", "-o", "out"]
            if combined:
                cmd.extend(["--cdc-sgdc", "clocks.sgdc", "--cdc-format", "json", "--conn-format", "json"])
            else:
                cmd.extend(["--format", "json", "--fail-on", "error"])
            if warn_partial:
                cmd.append("--conn-warn-partial-inputs" if combined else "--warn-partial-inputs")
            if ignore_nc:
                cmd.append("--conn-ignore-nc" if combined else "--ignore-nc")
            if disabled:
                cmd.append("--conn-no-check-drivers" if combined else "--no-check-drivers")
            proc = subprocess.run(cmd, cwd=tmp, timeout=30, capture_output=True, text=True, check=False)
            self.assertIn(proc.returncode, range(255), proc.stderr)
            report = Path(tmp, "out/conn" if combined else "out", "connect_report.json")
            doc = json.loads(report.read_text())
        hits = [i for i in doc["issues"] if i["type"] == "MULTIPLE_DRIVERS"]
        self.assertCountEqual([i["port"] for i in hits], expected)
        for issue in hits:
            self.assertEqual(issue["severity"], "ERROR")
            self.assertEqual(issue["driver_overlap"], [
                {"low": low, "high": high} for low, high in expected[issue["port"]]])
            self.assertEqual([r["level"] for r in doc["analysis"]["risks"]
                              if r["port"] == issue["port"]], ["HIGH"])
        if not combined:
            self.assertEqual(proc.returncode, min(254, sum(i["severity"] == "ERROR" for i in doc["issues"])))

        return doc["issues"]

    def test_output_and_assign_collisions(self):
        # Same RTL and 8 ns SGDC as the W415 run. The split and tri buses are controls.
        expected = {"top.dual": [(0, 3)], "top.overlap": [(2, 3)], "top.direct": [(0, 3)]}
        for combined in (False, True):
            self.check(RTL, expected, combined=combined)
            self.check(RTL, {}, combined=combined, disabled=True)
        fixed = RTL.replace("r(b,dual)", "r(b,)").replace("h(b,overlap[5:2])", "h(b,)").replace(
            "assign direct = b;", "")
        self.check(fixed, {})


if __name__ == "__main__":
    unittest.main()
