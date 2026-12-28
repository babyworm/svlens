"""Keep CDC control checks independent of mailbox data-hold and delivery."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
BENCH = Path(__file__).resolve().parents[1] / "bench/agent_review"
LOCAL = (BENCH / "receiver.sgdc").read_text()
CLOCKS = LOCAL.split("input -name")[0]


def mailbox(top):
    return (BENCH / "rtl" / f"{top}.sv").read_text()


def repaired(top):
    return (mailbox(top).replace("if (offer) payload", "if (accept) payload")
            .replace("published <= msg;", "published <= stage;"))


class MailboxControls(unittest.TestCase):
    def check(self, top="birch", *, rtl=None, sgdc=LOCAL, extended=True, extra=()):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "design.sv").write_text(rtl or repaired(top))
            (root / "ports.sgdc").write_text(f"current_design {top}\n" + sgdc)
            cmd = [BIN, "cdc", "design.sv", "--top", top, "--sgdc", "ports.sgdc",
                   "--data-delivery", BENCH / "delivery.yaml", "--format", "json", "-o", ".", "-q", *extra]
            if extended:
                cmd.append("--extended-checks")
            proc = subprocess.run(cmd, cwd=root, capture_output=True, text=True, timeout=30)
            self.assertIn(proc.returncode, range(255), proc.stderr)
            report = json.loads((root / "cdc_report.json").read_text())
            self.assertEqual(proc.returncode, min(254, report["summary"]["violations"]))
        rows = report["crossings"]
        signal = {"birch": "payload", "dune": "published", "cedar": "data_reg"}[top]
        data, = [r for r in rows if r["source"] == f"{top}.{signal}" and r["dest"] == f"{top}.result"
                 and "hold_check" in r]
        delivery, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
        return data, delivery, rows

    def test_local_enable_stays_variable(self):
        for top in ("birch", "cedar", "dune"):
            with self.subTest(top=top):
                row, delivery, _ = self.check(top)
                self.assertEqual((row["category"], row["sync_type"]), ("INFO", "mux_sync"))
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "proven"))
                notes = row["hold_check"]["assumptions"]
                self.assertEqual([s for s in notes if "allow" in s],
                                 [f"SGDC input {top}.allow is launched by dst."])

    def test_undeclared_foreign_and_disabled(self):
        for sgdc, extended in ((CLOCKS, True), (LOCAL.replace("-clock dst", "-clock src"), True), (LOCAL, False)):
            with self.subTest(sgdc=sgdc, extended=extended):
                row, delivery, _ = self.check(sgdc=sgdc, extended=extended)
                self.assertEqual(row["category"], "VIOLATION")
                self.assertIn("allow", row["hold_check"]["reason"])
                self.assertEqual(row["hold_check"]["unsettled_inputs"], ["birch.allow"])
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "proven"))

    def test_same_domain_must_match_period_and_edge(self):
        rtl = repaired("birch").replace("src, dst,", "src, dst, other,")
        for period, edge, expected in ((13, "posedge", "INFO"), (26, "posedge", "VIOLATION"),
                                       (13, "negedge", "VIOLATION")):
            with self.subTest(period=period, edge=edge):
                sgdc = CLOCKS + f"clock -name other -period {period} -domain B\ninput -name allow -clock other\n"
                row, _, _ = self.check(sgdc=sgdc, rtl=rtl.replace("posedge dst", f"{edge} dst"))
                self.assertEqual(row["category"], expected)

    def test_every_enable_needs_its_own_clock(self):
        rtl = (repaired("birch").replace("src, dst,", "src, dst, permit,")
               .replace("take = allow", "take = permit && allow"))
        for clock in ("", "src", "dst"):
            with self.subTest(clock=clock):
                sgdc = LOCAL + (f"input -name permit -clock {clock}\n" if clock else "")
                row, _, _ = self.check(rtl=rtl, sgdc=sgdc)
                self.assertEqual(row["category"], "INFO" if clock == "dst" else "VIOLATION")
                if clock != "dst":
                    self.assertIn("permit", row["hold_check"]["reason"])
                    self.assertNotIn("allow", row["hold_check"]["reason"])
                    self.assertEqual(row["hold_check"]["unsettled_inputs"], ["birch.permit"])
                else:
                    self.assertNotIn("unsettled_inputs", row["hold_check"])

    def test_waveform_and_asynchronous_groups_override_shared_domain(self):
        rtl = repaired("birch").replace("src, dst,", "src, dst, other,")
        sgdc = (CLOCKS.replace("dst -period", "dst -tag T1 -edge {0 6} -period")
                + "clock -name other -tag T2 -period 13 -domain B -edge {0 6}\ninput -name allow -clock other\n")
        for clocks, expected in ((sgdc, "INFO"), (sgdc.replace("B -edge {0 6}", "B -edge {1 7}"), "VIOLATION"),
                                 (sgdc + "sg_clock_group -group1 T1 -group2 T2\n", "VIOLATION")):
            with self.subTest(clocks=clocks):
                row, _, _ = self.check(sgdc=clocks, rtl=rtl)
                self.assertEqual(row["category"], expected)

    def test_a_sampled_clock_is_not_a_local_data_input(self):
        rtl = repaired("birch").replace("take = allow", "take = src")
        row, _, _ = self.check(rtl=rtl, sgdc=CLOCKS + "input -name src -clock dst\n")
        self.assertEqual(row["category"], "VIOLATION")
        self.assertIn("src", row["hold_check"]["reason"])

    def test_output_clock_cannot_change_a_hold_proof(self):
        before, _, _ = self.check(sgdc=CLOCKS)
        after, _, _ = self.check(sgdc=CLOCKS + "output -name result -clock dst\n")
        self.assertEqual(after["hold_check"], before["hold_check"])

    def test_foreign_qualifiers_still_need_review(self):
        for guard, signal in (("(toggle == synced)", "toggle"), ("payload[0]", "payload")):
            with self.subTest(guard=guard):
                rtl = repaired("birch").replace("take = allow", f"take = allow && {guard}")
                row, delivery, rows = self.check(rtl=rtl)
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "proven"))
                self.assertEqual(row["category"], "VIOLATION")
                self.assertTrue(any(r["source"] == f"birch.{signal}" and r["dest"] == "birch.receipt"
                                    and r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION" for r in rows))

    def test_permission_on_one_lane_cannot_cover_the_other(self):
        rtl = repaired("birch").replace(
            "result <= payload;\n            end",
            "result[0] <= payload[0];\n            end\n"
            "            if ((synced != receipt) && payload[0]) result[1] <= payload[1];")
        row, delivery, _ = self.check(rtl=rtl)
        self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "violated"))
        self.assertEqual(row["category"], "VIOLATION")

    def test_independent_failures(self):
        row, _, _ = self.check(extra=("--sync-stages", "3"))
        self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "unproven"))
        for top, hold in (("birch", "violated"), ("dune", "proven")):
            with self.subTest(top=top):
                row, delivery, _ = self.check(top, rtl=mailbox(top))
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), (hold, "violated"))


if __name__ == "__main__":
    unittest.main()
