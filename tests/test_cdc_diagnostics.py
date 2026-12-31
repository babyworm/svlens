"""Check what a reviewer sees without changing the CDC gate."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


BIN = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parents[1]
STAGED = ROOT / "bench/data_hold/staged.sv"
CLOCKS = (STAGED.parent / "stale.sgdc").read_text()
DECLARATION = """declarations:
  - id: EXT
    kind: protocol-assumed
    signal: "*.data_a"
    reason: External sender contract under review
"""


class Diagnostics(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        (self.work / "intent.yaml").write_text(DECLARATION)

    def run_cdc(self, top, rtl, *flags, code):
        cmd = [BIN, "cdc", "--top", top, rtl, "--format", "json", "-o", "out", *flags]
        proc = subprocess.run(cmd, cwd=self.work, text=True, capture_output=True, timeout=30)
        self.assertEqual(proc.returncode, code, proc.stderr)
        data = json.loads((self.work / "out/cdc_report.json").read_text())
        return proc, data["crossings"]

    def staged(self, *flags, code, period=7):
        (self.work / "clocks.sgdc").write_text(CLOCKS.replace("-period 2", f"-period {period}"))
        return self.run_cdc("staged", STAGED, "-G", "Early=1", "--sgdc", "clocks.sgdc",
                            "--data-hold-periodic", *flags, code=code)

    def test_declaration_does_not_hide_a_counterexample(self):
        _, raw = self.staged(code=1)
        crossing, = [r for r in raw if "hold_check" in r]
        for flags in ((), ("-q",), ("--strict", "--group-by-source")):
            with self.subTest(flags=flags):
                proc, rows = self.staged("--declare", "intent.yaml", *flags, code=0)
                row, = [r for r in rows if "declaration" in r]
                self.assertEqual(row["category"], "INFO")
                self.assertEqual(row["hold_check"], crossing["hold_check"])
                self.assertIn("warning:", proc.stderr)
                for part in (row["id"], crossing["id"], "EXT", "staged.data_a", "staged.data_b",
                             "data-hold violated", "periodic violated"):
                    self.assertIn(part, proc.stderr)
                self.assertIn("1 declared", proc.stdout)
        self.assertNotIn("--declare", crossing["recommendation"])
        self.assertIn("counterexample", crossing["recommendation"])

    def test_conditional_counterexample_is_distinct_from_a_waiver(self):
        rtl = ROOT / "tests/cdc/hold/initial_state.sv"
        proc, rows = self.run_cdc("startup", rtl, "--declare", "intent.yaml", code=0)
        self.assertIn("data-hold conditional", proc.stderr)
        self.assertNotIn("data-hold violated", proc.stderr)
        self.assertIn("power-up", proc.stderr)
        (self.work / "waive.yaml").write_text(
            'waivers:\n  - {id: W, pattern: "*.data_a", reason: "Separate review"}\n')
        proc, rows = self.run_cdc("startup", rtl, "--declare", "intent.yaml", "--waiver", "waive.yaml", code=0)
        self.assertTrue(any(r["category"] == "WAIVED" for r in rows))
        self.assertNotIn("counterexample", proc.stderr)
        self.assertNotIn("1 declared", proc.stdout)

    def test_agent_sees_candidate_writes_separately_from_the_two_declarations(self):
        for flags in ((), ("--declare", "intent.yaml")):
            with self.subTest(flags=flags):
                _, rows = self.staged(*flags, code=0 if flags else 1)
                row, = [r for r in rows if "hold_check" in r]
                self.assertEqual((row["source_line"], row["dest_line"]), (4, 4))
                for role, lines in (("source", [14, 19]), ("dest", [27, 32])):
                    sites = row[role + "_writes"]
                    self.assertEqual(sorted(site["line"] for site in sites), lines)
                    self.assertTrue(all(site["file"] == row[role + "_file"] and site["column"] > 0
                                        for site in sites))
                cmd = [sys.executable, "-B", ROOT / "scripts/report_convert.py", "--format", "agent",
                       "--cdc", "out/cdc_report.json", "--repo-root", ROOT, "--finding", row["id"]]
                finding, = json.loads(subprocess.check_output(cmd, cwd=self.work, timeout=30))["findings"]
                for role in ("source_writes", "dest_writes"):
                    expected = [dict(site, file=STAGED.relative_to(ROOT).as_posix()) for site in row[role]]
                    self.assertEqual(finding["evidence"][role], expected)

    def test_default_console_shows_both_sites_and_distinguishes_the_clock_models(self):
        proc, rows = self.staged(code=1, period=2)
        row, = [r for r in rows if "hold_check" in r]
        self.assertIn("Source: ", proc.stdout)
        self.assertIn("Destination: ", proc.stdout)
        for number in (4, 19, 32):
            self.assertIn(f"staged.sv:{number}:", proc.stdout)
        self.assertIn("Data-hold violated", proc.stdout)
        self.assertIn("periodic proven", proc.stdout)
        self.assertIn(row["hold_check"]["reason"], proc.stdout)
        self.assertIn("capture", proc.stdout)
        self.assertNotIn("event Replay", row["recommendation"])
        quiet, _ = self.staged("--quiet", code=1, period=2)
        self.assertEqual(len(quiet.stdout.splitlines()), 2)
        grouped, _ = self.staged("--group-by-source", code=1, period=2)
        self.assertNotIn("VIOLATION-1", grouped.stdout)

    def test_contract_error_names_the_field_without_strict_or_verbose(self):
        bad = (STAGED.parent / "delivery.yaml").read_text().replace("received: data_b", "received: invalid_q")
        (self.work / "transfer.yaml").write_text(bad)
        line = next(n for n, value in enumerate(bad.splitlines(), 1) if "received:" in value)
        for flags in ((), ("--quiet", "--group-by-source"), ("--strict",)):
            with self.subTest(flags=flags):
                proc, rows = self.staged("--data-delivery", "transfer.yaml", *flags,
                                         code=2 if "--strict" in flags else 1)
                row, = [r for r in rows if r["rule"] == "Data_delivery"]
                self.assertEqual(row["delivery_check"]["status"], "unsupported")
                reason = row["delivery_check"]["reason"]
                self.assertIn("staged.invalid_q", reason)
                self.assertIn("received", reason)
                self.assertIn(f"transfer.yaml:{line}", reason)
                self.assertIn(reason, proc.stderr + proc.stdout)
                self.assertIn("staged_word", proc.stderr + proc.stdout)

    def test_conflicting_contract_signals_keep_their_yaml_sites(self):
        bench = ROOT / "bench/agent_review"
        cases = (("reset", "rst_n", "dst", "dest_clock"),
                 ("received", "result", "msg", "sent"),
                 ("dest_clock", "dst", "src", "source_clock"),
                 ("sent", "msg", "allow", "received"),
                 ("progress_allow", "allow", "src", "source_clock"))
        for key, old, new, related in cases:
            with self.subTest(key=key):
                bad = (bench / "source.yaml").read_text().replace(f"{key}: {old}", f"{key}: {new}")
                (self.work / "check.yaml").write_text(bad)
                cmd = [BIN, "cdc", bench / "rtl/birch.sv", "--top", "birch", "--sgdc", bench / "receiver.sgdc",
                       "--extended-checks", "--data-delivery", "check.yaml", "--format", "json", "-o", "out"]
                proc = subprocess.run(cmd, cwd=self.work, text=True, capture_output=True, timeout=30)
                self.assertIn(proc.returncode, range(255), proc.stderr)
                for field in (key, related):
                    line = next(i for i, text in enumerate(bad.splitlines(), 1) if f"{field}:" in text)
                    self.assertIn(f"{field} at check.yaml:{line}", proc.stderr)

    def test_contract_mismatch_points_to_the_triggering_edge(self):
        proc, rows = self.staged("--data-delivery", STAGED.parent / "delivery.yaml", period=2, code=2)
        check, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
        self.assertIn(check["reason"], proc.stdout)
        self.assertIn(f"event {len(check['trace'])}", proc.stdout)
        self.assertIn("staged_word", proc.stdout)

    def test_non_gating_data_hold_still_names_the_counterexample_or_search_limit(self):
        rtl = ROOT / "tests/cdc/hold/payload_hold.sv"
        for flags, status in (((), "violated"), (("--data-hold-depth", "1"), "unproven")):
            for mode in ((), ("--quiet",), ("--strict",), ("--strict", "--group-by-source")):
                with self.subTest(flags=flags, mode=mode):
                    proc, rows = self.run_cdc("run_counter", rtl, *flags, *mode, code=int("--strict" in mode))
                    row, = [r for r in rows if "hold_check" in r]
                    self.assertEqual(row["category"], "CAUTION")
                    self.assertEqual(row["hold_check"]["status"], status)
                    output = proc.stdout + proc.stderr
                    self.assertIn(row["id"], output)
                    self.assertIn("Ac_cdc15", output)
                    self.assertIn(f"data-hold {status}", output.lower())
                    self.assertEqual(output.count(row["hold_check"]["reason"]), 1)
                    if not mode:
                        self.assertIn("payload_hold.sv:", proc.stderr)
        proc, rows = self.staged("--data-hold-depth", "1", "--declare", "intent.yaml", code=0)
        row, = [r for r in rows if "declaration" in r]
        self.assertEqual(row["hold_check"]["status"], "unproven")
        self.assertIn("data-hold unproven", proc.stderr)
        self.assertIn("EXT", proc.stderr)
        self.assertIn("staged.sv:19:", proc.stderr)
        self.assertNotIn("counterexample", proc.stderr + proc.stdout + row["recommendation"])

    def test_clean_declaration_has_no_counterexample_warning(self):
        rtl = ROOT / "tests/cdc/basic/02_missing_sync.sv"
        (self.work / "intent.yaml").write_text(DECLARATION.replace("*.data_a", "*.q_a"))
        proc, rows = self.run_cdc("missing_sync", rtl, "--declare", "intent.yaml", code=0)
        self.assertEqual(rows[0]["category"], "INFO")
        self.assertNotIn("counterexample", proc.stderr)
        self.assertNotIn("1 declared", proc.stdout)


if __name__ == "__main__":
    unittest.main()
