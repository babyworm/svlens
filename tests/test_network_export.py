"""Check that the stand-alone graph carries the same evidence as the viewer."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parents[1]
BENCH = ROOT / "bench" / "agent_review" / "rtl"
BUS = ROOT / "bench" / "cdc_structural" / "routes" / "bit_maps" / "top.sv"


class NetworkExport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)

    def invoke(self, mode, rtl, *args, fail=False):
        cmd = [BIN, mode, rtl, "--top", rtl.stem, "-o", self.out, *args]
        run = subprocess.run(cmd, check=False, cwd=self.out, capture_output=True, text=True, timeout=30)
        if fail:
            self.assertEqual(run.returncode, 255, run)
        else:
            self.assertIn(run.returncode, range(255), run.stderr)
        return run

    def test_json_only_matches_html_without_changing_diagnostics(self):
        for mode, rtl, stem in (("cdc", BUS, "cdc"), ("conn", BENCH / "atlas.sv", "connect")):
            with self.subTest(mode=mode):
                report = self.out / (stem + "_report.json")
                network = self.out / (stem + "_network.json")
                html = report.with_suffix(".html")
                baseline = self.invoke(mode, rtl, "--format", "json")
                self.assertFalse(network.exists())
                findings = json.loads(report.read_bytes())
                run = self.invoke(mode, rtl, "--format", "json", "--network-json")
                self.assertEqual(run.returncode, baseline.returncode)
                self.assertFalse(html.exists())
                self.assertEqual(json.loads(report.read_bytes()), findings)
                graph = json.loads(network.read_bytes())
                self.assertTrue(graph["edges"])
                if mode == "cdc":
                    self.assertTrue(graph["more_paths"])
                else:
                    self.assertTrue(any(e["source"].endswith(".wire_data") and e["dest"].endswith(".record")
                                        for e in graph["edges"]))
                self.invoke(mode, rtl, "--format", "html")
                tag = '<script id="network-data" type="application/json">'
                embedded = json.loads(html.read_text().split(tag, 1)[1].split("</script>", 1)[0])
                self.assertEqual(graph, embedded)

    def test_all_can_request_either_graph_or_both(self):
        root = self.out
        for option in ("--cdc-network-json", "--conn-network-json", "--network-json"):
            with self.subTest(option=option):
                path = self.out = root / option.removeprefix("--")
                path.mkdir()
                self.invoke("all", BENCH / "birch.sv", "--cdc-format=json", "--conn-format=table", "-q", option)
                self.assertFalse(list(path.rglob("*.html")))
                self.assertEqual((path / "cdc/cdc_network.json").is_file(), option != "--conn-network-json")
                self.assertEqual((path / "conn/connect_network.json").is_file(), option != "--cdc-network-json")

    def test_source_excerpts_stay_in_html(self):
        for mode, rtl, stem in (("cdc", BENCH / "birch.sv", "cdc"), ("conn", BENCH / "atlas.sv", "connect")):
            with self.subTest(mode=mode):
                self.invoke(mode, rtl, "--network-json", "--rtl-context", "--format", "json")
                marker = "payload <= msg" if mode == "cdc" else "assign record = wire_data"
                self.assertIn(marker, (self.out / (stem + "_report.html")).read_text().replace("\\u003c", "<"))
                self.assertNotIn(marker, (self.out / (stem + "_network.json")).read_text().replace("\\u003c", "<"))

    def test_unwritable_graph_is_a_tool_error(self):
        for mode, stem in (("conn", "connect"), ("cdc", "cdc")):
            with self.subTest(mode=mode):
                filename = stem + "_network.json"
                (self.out / filename).mkdir()
                run = self.invoke(mode, BENCH / "birch.sv", "--network-json", "--format", "json", fail=True)
                self.assertIn(filename, run.stderr)

    def test_switch_does_not_take_a_filename(self):
        for mode in ("cdc", "conn", "all"):
            with self.subTest(mode=mode):
                run = self.invoke(mode, BENCH / "birch.sv", "--network-json=unused", fail=True)
                self.assertIn("--network-json", run.stderr)
                self.assertFalse(list(self.out.rglob("*_network.json")))

    def test_graph_cannot_silently_replace_another_requested_output(self):
        path = self.out / "cdc_network.json"
        path.write_text("previous result")
        for option in ("--dump-graph", "--emit-sva"):
            with self.subTest(option=option):
                run = self.invoke("cdc", BENCH / "birch.sv", "--network-json", "--format", "json",
                                  option, path.name, fail=True)
                self.assertIn(path.name, run.stderr)
                self.assertEqual(path.read_text(), "previous result")

    def test_relative_dot_collision_in_fresh_directory(self):
        path = self.out / "cdc_network.json"
        run = self.invoke("cdc", BENCH / "birch.sv", "--network-json", "--format", "json",
                          "--dump-graph", path.name, fail=True)
        self.assertIn(path.name, run.stderr)
        self.assertFalse(path.exists())


if __name__ == "__main__":
    unittest.main()
