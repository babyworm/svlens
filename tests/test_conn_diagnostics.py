"""Exercise diagnostics using actual connection reports and elaborated RTL."""

import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parents[1]
WIDTH = "tests/sv/width_narrow_net.sv"


class ConnectionDiagnostics(unittest.TestCase):
    def report(self, top, rtl=WIDTH, *, waiver=None, extra=()):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        folder = Path(directory.name)
        cmd = [BIN, "conn", rtl, "--top", top, "--format", "all", "-o", folder, *extra]
        if waiver:
            path = folder / "waiver.yaml"
            path.write_text(f'waivers:\n  - pattern: "{waiver}"\n    type: WIDTH_MISMATCH\n')
            cmd.extend(["--waiver", path])
        proc = subprocess.run(cmd, cwd=ROOT, check=False, capture_output=True, text=True, timeout=30)
        self.assertIn(proc.returncode, range(255), proc.stderr)
        doc = json.loads((folder / "connect_report.json").read_text())
        self.assertEqual(proc.returncode, len(doc["issues"]), proc.stderr)
        self.console = proc.stdout
        self.markdown = (folder / "connect_report.md").read_text()
        self.folder = folder
        with (folder / "connection_matrix.csv").open() as matrix:
            self.statuses = [row["Status"] for row in csv.DictReader(matrix)]
        return doc

    def test_shared_narrowing_marks_all_affected_paths_once(self):
        for top in ("narrow_net_two_sinks_top", "narrow_net_inout_top"):
            with self.subTest(top=top):
                doc = self.report(top)
                issue, = doc["issues"]
                self.assertEqual(doc["summary"]["errors"], 1)
                expected = ["WIDTH_MISMATCH" if "narrowing" in c else "OK" for c in doc["connections"]]
                self.assertEqual(expected.count("WIDTH_MISMATCH"), 2)
                self.assertEqual(self.statuses, expected)
                self.assertEqual([c["status"] for c in doc["connections"]], self.statuses)
                other, = issue["related_paths"]
                endpoints = {(p["source"].split("[")[0], p["dest"].split("[")[0])
                             for p in doc["connections"] if "narrowing" in p}
                first = tuple(issue[k]["instance"] + "." + issue[k]["port"] for k in ("source", "dest"))
                self.assertEqual({first, (other["source"], other["dest"])}, endpoints)
                baseline = self.folder / "connect_report.json"
                repeated = self.report(top, extra=("--diff", baseline, "--fail-on-diff"))
                self.assertEqual(sum(repeated["diff"]["counts"].values()), 0)

    def test_independent_losses_and_waivers_stay_separate(self):
        for top in ("narrow_net_two_casts_top", "narrow_net_two_drivers_top"):
            with self.subTest(top=top):
                doc = self.report(top)
                self.assertEqual(len(doc["issues"]), 2)
                for issue in doc["issues"]:
                    self.assertNotIn("related_paths", issue)
        top = "narrow_net_two_sinks_top"
        waived = self.report(top, waiver=top + ".u_s.o_data")
        self.assertEqual(waived["issues"], [])
        self.assertEqual(len(waived["waived_issues"]), 1)
        self.assertEqual(self.statuses, ["OK", "OK"])
        self.assertEqual([c["status"] for c in waived["connections"]], self.statuses)

    def test_width_reports_distinguish_binding_sites_from_declarations(self):
        rtl = "bench/agent_review/rtl/atlas.sv"
        issue, = self.report("atlas", rtl)["issues"]
        self.assertEqual((issue["file"], issue["line"]), (rtl, 1))
        for name, line in (("source_binding", 11), ("dest_binding", 12)):
            binding = issue[name]
            self.assertEqual((binding["file"], binding["line"]), (rtl, line))
            text = (ROOT / rtl).read_text().splitlines()[line - 1]
            self.assertTrue(text[binding["column"] - 1:].startswith("record)"))
        for output in (self.console, self.markdown):
            self.assertIn("atlas.u_rx.record", output)
            self.assertIn("atlas.u_route.tag", output)
            self.assertIn(f"{rtl}:11:", output)
            self.assertIn(f"{rtl}:12:", output)

    def test_width_binding_without_a_peer_uses_the_port_direction(self):
        doc = self.report("width_boundary_top")
        by_port = {issue["port"]: issue for issue in doc["issues"]}
        sink = by_port["width_boundary_top.u_in.i_data"]
        driver = by_port["width_boundary_top.u_out.o_data"]
        self.assertEqual(sink["dest_binding"]["line"], 122)
        self.assertNotIn("source_binding", sink)
        self.assertEqual(driver["source_binding"]["line"], 125)
        self.assertNotIn("dest_binding", driver)

    def test_shared_loss_names_all_consumers_in_human_reports(self):
        top = "narrow_net_two_sinks_top"
        self.report(top)
        for output in (self.console, self.markdown):
            self.assertIn(f"{top}.u_j.i_data", output)
            self.assertIn(f"{top}.u_k.i_data", output)


if __name__ == "__main__":
    unittest.main()
