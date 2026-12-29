"""Check the value of a single outstanding transfer independently of data-hold."""

import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
BENCH = Path(__file__).resolve().parents[1] / "bench/data_hold"
sys.path.insert(0, str(BENCH.parent / "opentitan"))
from hold_probe.check import compare as compare_probe

CONTRACT = (BENCH / "delivery.yaml").read_text()
STAGED = (BENCH / "staged.sv").read_text()


class Delivery(unittest.TestCase):
    def run_case(self, *args, period: float = 2, high=False, rtl=STAGED, contract=CONTRACT, constraints=None, early=1):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            p.joinpath("top.sv").write_text(rtl)
            p.joinpath("delivery.yaml").write_text(contract)
            if constraints is None:
                constraints = ("clock -name clk_a -period 10 -domain A\n"
                               f"clock -name clk_b -period {period} -domain B\n")
            if high:
                constraints += "set_case_analysis -name ready -value 1\n"
            p.joinpath("clocks.sgdc").write_text(constraints)
            cmd = [BIN, "cdc", "--top", "staged", "-G", f"Early={early}", "top.sv",
                   "--sgdc", "clocks.sgdc", "--data-delivery", "delivery.yaml",
                   "--format", "json", "-o", "out", "-q", *args]
            proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, timeout=30, check=False)
            self.assertIn(proc.returncode, range(255), proc.stderr)
            report = json.loads((p / "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode, min(254, report["summary"]["violations"]))
            return report["crossings"]

    def check(self, *args, **kwargs):
        row, = [r for r in self.run_case(*args, **kwargs) if r["rule"] == "Data_delivery"]
        check = row["delivery_check"]
        self.assertEqual(check["name"], "staged_word")
        self.assertEqual(row["category"], {"proven": "INFO", "violated": "VIOLATION",
                                           "unsupported": "CAUTION", "unproven": "CAUTION"}[check["status"]])
        return check

    def test_stale_even_when_held(self):
        rows = self.run_case("--data-hold-periodic", high=True)
        hold, = [r["hold_check"] for r in rows if r["source"] == "staged.data_a" and r["dest"] == "staged.data_b"]
        self.assertEqual(hold["periodic"]["status"], "proven")
        delivery, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
        self.assertEqual((delivery["status"], delivery["failure"]), ("violated", "mismatch"))
        trace = delivery["trace"]
        self.assertEqual(trace[-1]["edge"], "D")
        self.assertTrue(trace[-1]["take"])
        self.assertNotEqual(trace[-1]["expected"], trace[-1]["received"])
        self.assertEqual([step["sent"] for step in trace if step["accept"]], [trace[-1]["expected"]])
        self.assertTrue(any("ready" in note for note in delivery["assumptions"]))

    def test_independent_pdr_labels(self):
        with (BENCH / "formal.csv").open() as f:
            for case in csv.DictReader(f):
                with self.subTest(case=case):
                    check = self.check(period=int(case["period_b_ps"]) / 1000, high=case["ready"] == "high",
                                       early=case["early"])
                    self.assertEqual(check["status"], case["delivery"])
                    self.assertEqual(check["clock_model"], "periodic")

    def test_first_acknowledgement_distinguishes_early_overwrite_from_late_change(self):
        fixture = BENCH.parent / "opentitan/hold_probe"
        with (fixture / "expected.csv").open() as stream:
            cases = list(csv.DictReader(stream))
        self.assertEqual(len({c["id"] for c in cases}), 6)
        for case in cases:
            with self.subTest(case=case["id"]), tempfile.TemporaryDirectory() as tmp:
                compare_probe(Path(tmp), BIN, int(case["write_edge"]), int(case["otp_per_main"]),
                              (int(case["late_phases"]), int(case["mismatch_phases"])))

    def test_delivery_and_data_hold_against_sweep(self):
        with (BENCH / "sweep.csv").open() as stream:
            for case in csv.DictReader(stream):
                with self.subTest(case=case):
                    rows = self.run_case("--data-hold-periodic", period=int(case["period_b_ps"]) / 1000,
                                         high=case["ready"] == "high")
                    hold, = [r["hold_check"] for r in rows if r["source"] == "staged.data_a"
                             and r["dest"] == "staged.data_b"]
                    delivery, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
                    self.assertEqual(hold["periodic"]["status"], case["data_hold"])
                    self.assertEqual(delivery["status"], case["delivery"])

    def test_sdc_and_combined_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            for mode, expected in (("asynchronous", "proven"), ("physically_exclusive", "unsupported")):
                with self.subTest(mode=mode):
                    sdc = (BENCH / "staged.sdc").read_text().replace("-asynchronous", "-" + mode)
                    Path(tmp, "timing.sdc").write_text(sdc)
                    cmd = [BIN, "all", "--top", "staged", "-G", "Early=1", BENCH / "staged.sv",
                           "--cdc-sdc", "timing.sdc", "--cdc-data-delivery", BENCH / "delivery.yaml",
                           "--cdc-format", "all", "-o", mode, "-q"]
                    proc = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, timeout=30, check=False)
                    self.assertIn(proc.returncode, range(255), proc.stderr)
                    out = Path(tmp, mode, "cdc")
                    rows = json.loads((out / "cdc_report.json").read_text())["crossings"]
                    delivery, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
                    self.assertEqual(delivery["status"], expected)
                    self.assertIn("staged_word", (out / "cdc_report.md").read_text())

    def test_missing_period_and_budget_do_not_prove(self):
        no_period = "clock -name clk_a -domain A\nclock -name clk_b -domain B\n"
        self.assertEqual(self.check(constraints=no_period)["status"], "unsupported")
        self.assertEqual(self.check("--data-hold-depth", "1")["status"], "unproven")
        self.assertEqual(self.check("--data-hold-bdd-nodes", "4")["status"], "unproven")
        self.assertEqual(self.check("--data-hold-max-steps", "1")["status"], "unproven")
        free = CONTRACT.replace("periodic", "free")
        self.assertEqual(self.check(constraints=no_period, contract=free)["status"], "violated")

    def test_empty_traffic_cannot_pass(self):
        check = self.check(rtl=STAGED.replace("send &&", "1'b0 &&"))
        self.assertEqual(check["status"], "unproven")

    def test_protocol_errors(self):
        for old, new, failure in (("ready && seen != ack", "ready", "unexpected_take"),
                                  ("send && !pending && req == done_a", "send", "overwrite")):
            with self.subTest(failure=failure):
                check = self.check(rtl=STAGED.replace(old, new), period=13)
                self.assertEqual((check["status"], check["failure"]), ("violated", failure))

    def test_word_delivery_checks_each_bit_after_the_update(self):
        rtl = (STAGED.replace("ready, d,", "ready, input logic [1:0] d,")
               .replace("take, data_a, data_b, ack", "take, ack, output logic [1:0] data_a, data_b")
               .replace("logic req, pending, saved;", "logic req, pending; logic [1:0] saved;"))
        self.assertEqual(self.check(rtl=rtl, early=0)["status"], "proven")
        swapped = rtl.replace("data_b <= data_a;", "data_b <= {data_a[0], data_a[1]};")
        failed = self.check(rtl=swapped, early=0)
        self.assertEqual(failed["failure"], "mismatch")
        sample = failed["trace"][-1]
        self.assertEqual(len(sample["expected"]), 2)
        self.assertNotEqual(sample["received"], sample["expected"])
        self.assertEqual(sample["received"][::-1], sample["expected"])

    def test_multiple_contracts_and_clock_models(self):
        other = (CONTRACT.split("transfers:\n")[1].replace("periodic", "free")
                 .replace("staged_word", "any_order").replace("sent: d", "sent: staged.d"))
        rows = self.run_case(period=13, contract=CONTRACT + other)
        results = {r["delivery_check"]["name"]: r["delivery_check"]["status"]
                   for r in rows if r["rule"] == "Data_delivery"}
        self.assertEqual(results, {"staged_word": "proven", "any_order": "violated"})

    def test_coincident_clock_contract_is_unsupported(self):
        clocks = ("clock -name clk_a -period 10 -domain A -tag src -edge {0 5}\n"
                  "clock -name clk_b -period 10 -domain A -tag dst -edge {0 5}\n")
        self.assertEqual(self.check(constraints=clocks)["status"], "unsupported")
        self.assertEqual(self.check(constraints=clocks, contract=CONTRACT.replace("periodic", "free"))["status"],
                         "unsupported")
        async_pair = clocks + "sg_clock_group -asynchronous -group1 src -group2 dst\n"
        self.assertEqual(self.check(constraints=async_pair)["status"], "proven")

    def test_both_asynchronous_reset_polarities(self):
        for active, edge in ((0, "negedge"), (1, "posedge")):
            with self.subTest(active=active):
                rtl = STAGED.replace(") begin\n        if (!rst_n)",
                                     f" or {edge} rst_n) begin\n        if (rst_n == 1'b{active})")
                self.assertEqual(rtl.count(f"or {edge} rst_n"), 2)
                contract = CONTRACT.replace("reset_active: 0", f"reset_active: {active}")
                self.assertEqual(self.check(rtl=rtl, contract=contract, early=0)["status"], "proven")

    def test_additional_sgdc_reset_is_not_free_data(self):
        rtl = STAGED.replace("rst_n, send", "rst_n, rst_alt_n, send").replace("if (!rst_n)", "if (!rst_n || !rst_alt_n)")
        clocks = ("clock -name clk_a -period 10 -domain A\nclock -name clk_b -period 13 -domain B\n"
                  "reset -name rst_n -value 0 -sync\nreset -name rst_alt_n -value 0 -sync\n")
        result = self.check(rtl=rtl, constraints=clocks, early=0)
        self.assertEqual(result["status"], "proven")
        self.assertTrue(any("rst_alt_n" in note for note in result["assumptions"]))

    def test_inverted_reset_contract_conflict_is_not_proven(self):
        rtl = STAGED.replace("logic req,", "wire clear = ~rst_n; logic req,")
        clocks = ("clock -name clk_a -period 10 -domain A\nclock -name clk_b -period 13 -domain B\n"
                  "reset -name clear -value 0 -sync\n")
        self.assertEqual(self.check(rtl=rtl, constraints=clocks, early=0)["status"], "unsupported")

    def test_missing_case_assumption_is_not_silently_discarded(self):
        clocks = ("clock -name clk_a -period 10 -domain A\nclock -name clk_b -period 13 -domain B\n"
                  "set_case_analysis -name missing -value 1\n")
        self.assertEqual(self.check(constraints=clocks)["status"], "unsupported")

    def test_incompatible_reset_or_other_clock_is_not_safe(self):
        bad = CONTRACT.replace("reset_active: 0", "reset_active: 1")
        self.assertEqual(self.check(contract=bad)["status"], "unsupported")
        falling = STAGED.replace("posedge clk_a", "negedge clk_a")
        self.assertEqual(self.check(rtl=falling)["status"], "unsupported")

    def test_reject_invalid_binding(self):
        for field in ("unknown", "ready", "saved"):
            with self.subTest(received=field):
                self.assertEqual(self.check(contract=CONTRACT.replace("data_b", field))["status"], "unsupported")


if __name__ == "__main__":
    unittest.main()
