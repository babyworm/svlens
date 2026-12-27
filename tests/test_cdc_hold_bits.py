"""Check whether an invariant event lane is the sender's only path into a receiver."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
BASE = """current_design usb_bits
clock -name tx -domain TX
clock -name rx -domain RX
reset -name rst_n -value 0 -async
"""
IDLE = "set_case_analysis -name request -value 0\n"
RTL = """
module usb_bits(input logic tx, rx, rst_n, request, select_i, other, load,
                input logic [2:0] events, output logic received);
    logic [4:0] sender;
    always_ff @(posedge tx or negedge rst_n)
        if (!rst_n) sender <= '0;
        else sender <= {~sender[4], request, events};

    always_ff @(posedge rx or posedge load)
        if (load) received <= ASYNC_DATA;
        else received <= ENABLE ? DATA : other;
endmodule
"""


class HoldBits(unittest.TestCase):
    def observe(self, data="sender[3]", enable="select_i", async_data="1'b0", mode=IDLE):
        rtl = RTL.replace("ASYNC_DATA", async_data).replace("ENABLE", enable).replace("DATA", data)
        return self.check_rtl(rtl, mode)

    def check_rtl(self, rtl, mode):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "event.sv").write_text(rtl)
            (root / "event.sgdc").write_text(BASE + mode)
            proc = subprocess.run(
                [BIN, "cdc", "--top", "usb_bits", "event.sv", "--sgdc", "event.sgdc",
                 "--format", "json", "-q", "-o", "out"],
                cwd=root, text=True, capture_output=True, check=False,
            )
            self.assertIn(proc.returncode, range(255), proc.stderr)
            rows = json.loads((root / "out/cdc_report.json").read_bytes())["crossings"]
        row, = [r for r in rows if r["source"] == "usb_bits.sender" and r["dest"] == "usb_bits.received"
                and r["rule"] == "Ac_cdc01"]
        self.assertEqual(row["category"], "VIOLATION", row)
        return row["hold_check"]

    def test_event_filter_requires_the_same_clock_before_mode_folding(self):
        # Entering gate=1 while rx is high can advance only the history.
        rtl = """
module usb_bits(input logic tx, rx, rst_n, pin, gate, other, load, output logic received);
    logic first, second, alert;
    logic [2:0] history;
    logic [1:0] sender;
    DELAY
    always @(posedge rx or negedge rst_n)
        if (!rst_n) {second, first} <= '0;
        else {second, first} <= {first, pin};
    wire sample = CLOCK;
    always_ff @(posedge sample or negedge rst_n)
        if (!rst_n) begin
            history <= 0;
            alert <= 0;
        end else begin
            history <= {history[1:0], !second};
            alert <= &history;
        end
    always_ff @(posedge tx or negedge rst_n)
        if (!rst_n) sender <= 0;
        else sender <= {other, alert};
    always_ff @(posedge rx) if (load) received <= sender[0];
endmodule
"""
        mode = "set_case_analysis -name pin -value 1\nset_case_analysis -name gate -value 1\n"
        for clock, delay in (("rx", ""), ("rx & gate", ""), ("rx", "initial #100 second = 0;")):
            with self.subTest(clock=clock, delay=delay):
                check = self.check_rtl(rtl.replace("CLOCK", clock).replace("DELAY", delay), mode)
                if clock == "rx" and not delay:
                    self.assertEqual(check.get("invariant_bits"), ["sender[0]"], check)
                else:
                    self.assertNotIn("invariant_bits", check)
        # A low pin fills an 18-bit history after the replay limit.
        late = rtl.replace("CLOCK", "rx").replace("DELAY", "")
        late = late.replace("[2:0] history", "[17:0] history").replace("history[1:0]", "history[16:0]")
        check = self.check_rtl(late, mode.replace("pin -value 1", "pin -value 0"))
        self.assertNotIn("invariant_bits", check)

    def test_delayed_assignment_can_override_retention(self):
        base = RTL.replace("ASYNC_DATA", "1'b0").replace("ENABLE", "select_i").replace("DATA", "sender[3]")
        for value, extra in (
            ("request", "initial #100 sender[3] = 1;"),
            ("sender[3]", "initial #100 sender[3] = 1;"),
            ("guard", """logic guard;
                initial #100 guard = 1;
                always @(posedge tx or negedge rst_n)
                    if (!rst_n) guard <= 0; else guard <= guard;"""),
        ):
            with self.subTest(value=value):
                rtl = base.replace("always_ff @(posedge tx", extra + "\n    always @(posedge tx")
                check = self.check_rtl(rtl.replace("sender[4], request", "sender[4], " + value), IDLE)
                self.assertNotIn("invariant_bits", check)
                self.assertNotEqual(check["status"], "proven", check)

    def test_only_bit_three_reaches_receiver(self):
        check = self.observe()
        self.assertNotIn("reset_invariant", check)
        self.assertNotIn("source_invariant", check)
        self.assertEqual(check["status"], "proven")
        self.assertEqual(check["invariant_bits"], ["sender[3]"])
        for name in ("usb_bits.rst_n", "usb_bits.request"):
            self.assertIn(name, " ".join(check["assumptions"]))

    def test_changing_bit_is_observable(self):
        for variant in (
            {"data": "sender[3] ^ sender[4]"},
            {"enable": "sender[4]"},
            {"async_data": "sender[4]"},
            {"mode": ""},
            {"mode": "set_case_analysis -name sender[3] -value 0\n"},
            {"data": "sender[3] ^ sender[4]", "mode": IDLE + "set_case_analysis -name sender[4] -value 0\n"},
        ):
            with self.subTest(**variant):
                check = self.observe(**variant)
                if "async_data" in variant:
                    self.assertIn(check["status"], ("unproven", "violated"), check)
                else:
                    self.assertEqual(check["status"], "violated", check)
                    self.assertTrue(check["trace"], check)
                self.assertNotIn("reset_invariant", check)
                self.assertNotIn("source_invariant", check)


if __name__ == "__main__":
    unittest.main()
