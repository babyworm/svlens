"""Check agent revision comparisons against real byte interface reports."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parents[1]
RTL = ROOT / "bench/agent_review/rtl"
CONVERT = ROOT / "scripts/report_convert.py"


class AgentConnections(unittest.TestCase):
    def report(self, top, edit=None, errors=0):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        folder = Path(directory.name)
        rtl = (RTL / f"{top}.sv").read_text()
        if edit:
            old, new = edit
            self.assertEqual(rtl.count(old), 1)
            rtl = rtl.replace(old, new)
        (folder / "design.sv").write_text(rtl)
        cmd = [BIN, "conn", "design.sv", "--top", top, "--format", "json", "-o", ".", "-q"]
        proc = subprocess.run(cmd, cwd=folder, capture_output=True, text=True, check=False, timeout=30)
        self.assertEqual(proc.returncode, errors, proc.stderr)
        report = folder / "connect_report.json"
        self.assertEqual(len(json.loads(report.read_text())["issues"]), errors)
        return report

    def agent(self, report, *args):
        cmd = [sys.executable, "-B", CONVERT, "--format", "agent", "--conn", report, *args]
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False, timeout=30)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return json.loads(proc.stdout)

    def test_atlas_both_slices_clear_the_error_but_map_different_bits(self):
        before = self.report("atlas", errors=1)
        issue, = self.agent(before, "--finding", "conn:0")["findings"]
        self.assertEqual(issue["rule"], "WIDTH_MISMATCH")
        for low in (0, 4):
            with self.subTest(low=low):
                after = self.report("atlas", (".tag(record)", f".tag(record[{low + 2}:{low}])"))
                changes = self.agent(after, "--before-conn", before)["changes"]
                missing, = [row for row in changes if row["kind"] == "conn"]
                self.assertEqual(missing["key"], issue["key"])
                self.assertEqual(missing["change"], "not_observed")
                self.assertEqual(missing["before"]["recheck_port"], "atlas.u_route.tag")
                self.assertIsNone(missing["after"])
                mapping, = [row for row in changes if row["kind"] == "connection"]
                self.assertEqual(mapping["change"], "changed")
                self.assertEqual(mapping["port"], issue["recheck_port"])
                self.assertEqual(mapping["before"]["edges"][0]["status"], "WIDTH_MISMATCH")
                lookup = self.agent(after, "--port", issue["recheck_port"])
                self.assertEqual(mapping["after"]["edges"], lookup["connections"])
                edge, = lookup["connections"]
                self.assertEqual(edge["status"], "OK")
                self.assertEqual(edge["source_bits"], {"low": low, "high": low + 2})

    def test_lumen_reports_bit_changes_even_when_both_issue_lists_are_empty(self):
        before = self.report("lumen")
        after = self.report("lumen", ("samples[3 +: 3]", "samples[4 +: 3]"))
        change, = self.agent(after, "--before-conn", before)["changes"]
        self.assertEqual(change["kind"], "connection")
        self.assertEqual(change["change"], "changed")
        self.assertEqual(change["port"], "lumen.u_decode.code")
        for side, low in (("before", 3), ("after", 4)):
            edge, = change[side]["edges"]
            self.assertEqual(edge["status"], "OK")
            self.assertEqual(edge["source_bits"], {"low": low, "high": low + 2})
            self.assertEqual(edge["dest_bits"], {"low": 0, "high": 2})
            self.assertEqual(edge["pointer"], "/connections/0")

    def test_ember_unchanged_ascending_bus_has_no_revision_changes(self):
        before, after = self.report("ember"), self.report("ember")
        self.assertEqual(self.agent(after, "--before-conn", before)["changes"], [])
        edge, = self.agent(after, "--port", "ember.u_tag.code")["connections"]
        # Indices 5 through 7 of [0:7] are the three rightmost bits.
        self.assertEqual(edge["source_bits"], {"low": 0, "high": 2})


if __name__ == "__main__":
    unittest.main()
