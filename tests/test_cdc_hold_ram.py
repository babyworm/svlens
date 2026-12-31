"""Keep both structural RAM crossings when a mode disables just one port."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
A_TO_B = ("ram.mem[a_addr_i]", "ram.b_rdata_o")
B_TO_A = ("ram.mem[b_addr_i]", "ram.a_rdata_o")
RTL = """module ram(input logic clk_a, clk_b, req_a, req_b, write_a, write_b, bypass,
    input logic [7:0] a_addr_i, b_addr_i, a_wdata_i, b_wdata_i,
    input logic [1:0] a_mask, b_mask,
    output logic [7:0] a_rdata_o, b_rdata_o);
    logic [7:0] mem [0:255];
    always @(posedge clk_a) begin
        if (req_a) begin
            if (write_a) mem[a_addr_i] <= a_wdata_i;
            else a_rdata_o <= mem[a_addr_i];
        end
    end
    always @(posedge clk_b) begin
        if (req_b) begin
            if (write_b) mem[b_addr_i] <= b_wdata_i;
            else b_rdata_o <= mem[b_addr_i];
        end EXTRA
    end
endmodule
"""


class HoldRam(unittest.TestCase):
    def report(self, level, rtl=RTL, extra="", *, other=(), reset=""):
        sgdc = "current_design ram\nclock -name clk_a -domain A\nclock -name clk_b -domain B\n"
        sgdc += reset
        if level is not None:
            sgdc += f"set_case_analysis -name req_b -value {level}\n"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "ram.sv").write_text(rtl.replace("EXTRA", extra))
            (root / "ram.sgdc").write_text(sgdc)
            proc = subprocess.run(
                [BINARY, "cdc", "--top", "ram", "ram.sv", "--sgdc", "ram.sgdc", "--format", "json", "-q", "-o", "out"],
                cwd=root, capture_output=True, text=True, check=False,
            )
            self.assertIn(proc.returncode, range(1, 255), proc.stderr)
            rows = json.loads((root / "out/cdc_report.json").read_bytes())["crossings"]
        pairs = [(r["source"], r["dest"]) for r in rows]
        self.assertCountEqual(pairs, [A_TO_B, B_TO_A, *other])
        return dict(zip(pairs, rows, strict=True))

    def check_pair(self, row, masked):
        check = row["hold_check"]
        self.assertEqual((row["category"], row["rule"], row["sync_type"]), ("VIOLATION", "Ac_cdc01", "none"), row)
        self.assertEqual(check.get("mode_masked", False), masked, row)
        self.assertEqual(check["status"] == "proven", masked, row)
        if masked:
            self.assertIn("req_b", " ".join(check["assumptions"]))
            self.assertFalse(check["trace"])

    def test_disabled_port_blocks_both_directions(self):
        # OpenTitan writes each enabled group of bits in a loop.
        lanes = RTL
        for p in ("a", "b"):
            lanes = lanes.replace(
                f"mem[{p}_addr_i] <= {p}_wdata_i;",
                f"""begin
                for (int i = 0; i < 2; i++)
                    if ({p}_mask[i]) mem[{p}_addr_i][4*i+:4] <= {p}_wdata_i[4*i+:4];
            end""",
            )
        for rtl in (RTL, lanes):
            rows = self.report(0, rtl)
            for pair, row in rows.items():
                with self.subTest(loop=rtl == lanes, pair=pair):
                    self.check_pair(row, True)

    def test_disabled_read_preserves_a_reset_held_producer(self):
        rtl = RTL.replace("logic [7:0] mem", """
    logic payload;
    always_ff @(posedge clk_a or negedge req_b)
        if (!req_b) payload <= 0;
        else payload <= bypass;
    logic [7:0] mem""").replace("<= mem[b_addr_i];", "<= mem[b_addr_i] ^ {8{payload}};")
        pair = ("ram.payload", "ram.b_rdata_o")
        row = self.report(0, rtl, other=[pair])[pair]
        self.assertEqual(row["category"], "VIOLATION", row)
        self.assertTrue(row["hold_check"].get("reset_held"), row)

    def test_request_derived_from_reset(self):
        rtl = RTL.replace("req_a, req_b,", "req_a, rst_n, arm,").replace("logic [7:0] mem", """
    logic active;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) active <= 0;
        else active <= active | arm;
    wire req_b = active & bypass;
    logic [7:0] mem""")
        reset = "reset -name rst_n -value 0 -async\n"
        off = "set_case_analysis -name arm -value 0\n"
        for mode, expect in ((reset + off, True), (reset, False), (off, False)):
            for pair, row in self.report(None, rtl, reset=mode).items():
                with self.subTest(pair=pair, mode=mode):
                    check = row["hold_check"]
                    self.assertEqual(check.get("reset_masked", False), expect, row)
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertEqual(check["status"] == "proven", expect)
                    if expect:
                        self.assertIn("rst_n", " ".join(check["assumptions"]))
                        self.assertIn("memory read port" if pair == A_TO_B else "memory write port", check["reason"])
                        self.assertIn("Other ports", check["reason"])

        for variant in (
            rtl.replace("if (req_b)", "if (req_b || bypass)"),
            rtl.replace("<= b_wdata_i", "<= #10 b_wdata_i"),
            rtl.replace("if (req_b) begin", "if (req_b) begin wait (bypass);"),
            rtl.replace("if (req_b) begin", "if (req_b) begin @(posedge clk_b);"),
            rtl.replace("logic active;", "logic active; initial #100 active = 1;").replace("always_ff", "always"),
        ):
            for row in self.report(None, variant, reset=reset + off).values():
                self.assertFalse(row["hold_check"].get("reset_masked"), row)

    def test_system_reset_must_reach_the_request(self):
        rtl = RTL.replace("req_a, req_b,", "req_a, rst_n, enable,").replace("logic [7:0] mem", """
    logic active;
    wire local_n = rst_n OP enable;
    always_ff @(posedge clk_b or negedge local_n)
        if (!local_n) active <= 0;
        else active <= active;
    wire req_b = active & bypass;
    logic [7:0] mem""")
        reset = "reset -name rst_n -value 0 -async\n"
        for op in ("&", "|"):
            for pair, row in self.report(None, rtl.replace(" OP ", f" {op} "), reset=reset).items():
                with self.subTest(op=op, pair=pair):
                    check = row["hold_check"]
                    self.assertEqual(check.get("reset_masked", False), op == "&", row)
                    self.assertEqual(row["category"], "VIOLATION")

    def test_active_or_unconstrained_port(self):
        for level in (1, None):
            for pair, row in self.report(level).items():
                with self.subTest(level=level, pair=pair):
                    self.check_pair(row, False)

    def test_other_access_survives_disabled_request(self):
        for extra, pair in (
            ("else b_rdata_o <= mem[b_addr_i];", A_TO_B),
            ("b_rdata_o <= mem[b_addr_i];", A_TO_B),
            ("mem[b_addr_i] <= b_wdata_i;", B_TO_A),
        ):
            with self.subTest(extra=extra):
                self.check_pair(self.report(0, extra=extra)[pair], False)

    def test_request_bypass_keeps_both_directions_live(self):
        for pair, row in self.report(0, RTL.replace("if (req_b)", "if (req_b || bypass)")).items():
            with self.subTest(pair=pair):
                self.check_pair(row, False)


if __name__ == "__main__":
    unittest.main()
