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
OPEN_PINS = "bench/conn_open/pins.sv"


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

    def test_open_pins_preserve_the_declaration_and_show_the_instance_syntax(self):
        labels = json.loads((ROOT / OPEN_PINS).with_name("labels.json").read_text())
        descriptions = {"explicit_open": "Explicitly open port",
                        "empty_positional": "Empty positional slot",
                        "omitted": "Port omitted from instance"}
        for top, case in labels["tops"].items():
            with self.subTest(top=top):
                doc = self.report(top, OPEN_PINS)
                issues = {issue["port"]: issue for issue in doc["issues"]}
                self.assertEqual(doc["summary"]["warnings"], len(case["open"]))
                self.assertEqual(issues.keys(), {f"{top}.{pin}" for pin in case["open"]})
                for pin, expected in case["open"].items():
                    row = issues[f"{top}.{pin}"]
                    self.assertEqual((row["type"], row["severity"]), ("DANGLING_OUTPUT", "WARN"))
                    line, column = labels["declarations"][pin.split(".")[-1]]
                    self.assertEqual((row["file"], row["line"], row["column"]), (OPEN_PINS, line, column))
                    self.assertNotIn("source_binding", row)
                    self.assertNotIn("dest_binding", row)
                    if expected is None:
                        self.assertNotIn("open_port", row)
                        continue
                    self.assertEqual(row.get("open_port"), {"file": OPEN_PINS, **expected})
                    site = f'{OPEN_PINS}:{expected["line"]}:{expected["column"]}'
                    for output in (self.console, self.markdown):
                        self.assertIn(f'{descriptions[expected["kind"]]} at {site}', output)
                        self.assertIn(f"declaration at {OPEN_PINS}:{line}:{column}", output)

    def test_open_pin_context_survives_waiver_and_matches_older_reports(self):
        top = "open_pins"
        doc = self.report(top, OPEN_PINS)
        baseline = self.folder / "connect_report.json"
        for row in doc["issues"]:
            row.pop("open_port", None)
        baseline.write_text(json.dumps(doc))
        repeated = self.report(top, OPEN_PINS, extra=("--diff", baseline, "--fail-on-diff"))
        self.assertEqual(sum(repeated["diff"]["counts"].values()), 0)
        waiver = self.folder / "waiver.yaml"
        waiver.write_text("waivers:\n  - pattern: open_pins.u_named.payload\n    type: DANGLING_OUTPUT\n")
        waived = self.report(top, OPEN_PINS, extra=("--waiver", waiver))
        row, = waived["waived_issues"]
        self.assertEqual(row.get("open_port"), {"file": OPEN_PINS, "line": 18, "column": 10,
                                                "kind": "explicit_open"})

    def test_shared_loss_names_all_consumers_in_human_reports(self):
        top = "narrow_net_two_sinks_top"
        self.report(top)
        for output in (self.console, self.markdown):
            self.assertIn(f"{top}.u_j.i_data", output)
            self.assertIn(f"{top}.u_k.i_data", output)

    def test_conflicts_distinguish_assignment_and_output_driver_sites(self):
        rtl = "tests/conn/paired/drivers.sv"
        by_wire = {issue["port"]: issue for issue in self.report("top", str(rtl))["issues"]}
        overlap = by_wire["top.overlap"]
        self.assertEqual(overlap["line"], 9)
        self.assertEqual(overlap["driver_overlap"], [{"low": 2, "high": 3}])
        sites = overlap["driver_sites"]
        self.assertEqual({(s["port"], s["line"], s["low"], s["high"]) for s in sites},
                         {("top.l.y", 13, 0, 3), ("top.h.y", 13, 2, 5)})
        self.assertEqual(len({s["column"] for s in sites}), 2)
        direct = by_wire["top.direct"]["driver_sites"]
        self.assertEqual({s["line"] for s in direct}, {16, 17})
        self.assertTrue(all("port" not in s and s["file"] == rtl for s in direct))
        for output in (self.console, self.markdown):
            self.assertIn("top.l.y", output)
            self.assertIn("top.h.y", output)
            self.assertIn(f"{rtl}:16:", output)
            self.assertIn(f"{rtl}:17:", output)

    def test_reordered_undriven_bits_retain_the_upstream_offsets(self):
        self.report("top", "tests/conn/paired/input_gaps.sv", extra=("--warn-partial-inputs",))
        for output in (self.console, self.markdown):
            self.assertIn("top.direct_source[7:4]", output)
            self.assertIn("direct partial input", output)

    def test_nonoverlapping_driver_on_the_same_wire_is_not_implicated(self):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp) / "partial.sv"
            rtl.write_text("module top(input wire [7:0] a, b, output wire [7:0] d);\n"
                           "  assign d[3:0] = a[3:0];\n"
                           "  assign d[2:1] = b[2:1];\n"
                           "  assign d[7:4] = b[7:4];\n"
                           "endmodule\n")
            issue, = self.report("top", str(rtl))["issues"]
            self.assertEqual(issue["driver_overlap"], [{"low": 1, "high": 2}])
            self.assertEqual({s["line"] for s in issue["driver_sites"]}, {2, 3})


if __name__ == "__main__":
    unittest.main()
