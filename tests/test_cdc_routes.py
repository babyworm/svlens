"""Score asynchronous FF pairs from independently checked structural examples."""

import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
CASES = Path(__file__).resolve().parents[1] / "bench/cdc_structural/routes"


class RouteEvidence(unittest.TestCase):
    def run_case(self, rtl, *args):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            cmd = [BINARY, "cdc", "--top", "top", "top.sv", "--strict", "--format", "all", "-q", "-o", ".", *args]
            run = subprocess.run(cmd, check=False, cwd=tmp, capture_output=True, text=True, timeout=30)
            self.assertIn(run.returncode, range(255), run.stderr)
            report = json.loads(Path(tmp, "cdc_report.json").read_text())
            html = Path(tmp, "cdc_report.html").read_text()
        tag = '<script id="network-data" type="application/json">'
        net = json.loads(html.split(tag, 1)[1].split("</script>", 1)[0])
        return report["crossings"], net

    def test_bypass_has_only_the_sources_and_roles_of_its_selected_arm(self):
        with (CASES / "bypass.csv").open() as file:
            cases = list(csv.DictReader(file))
        self.assertEqual(len(cases), 8)
        expected = {"control": ("VIOLATION", "Ac_cdc01", "none"),
                    "logic": ("CAUTION", "Ac_cdc02", "two_ff"),
                    "copy": ("INFO", "Ac_cdc01", "two_ff")}
        for flags in ((), ("--extended-checks",)):
            rows, net = self.run_case((CASES / "bypass.sv").read_text(), *flags)
            nodes = [n["name"] for n in net["nodes"]]
            edges = {(nodes[a], nodes[b]): bits for (a, b, *_), bits in zip(net["edges"], net["edge_bits"], strict=True)}
            for case in cases:
                pair = "top." + case["launch"], "top." + case["first"]
                role = case["role"]
                with self.subTest(pair=pair, flags=flags):
                    found = [(r["category"], r["rule"], r["sync_type"]) for r in rows
                             if (r["source"], r["dest"]) == pair and r["rule"].startswith("Ac_cdc")]
                    if role == "absent":
                        self.assertEqual(found, [])
                        self.assertNotIn(pair, edges)
                    else:
                        self.assertEqual(found, [expected[role]])
                        mapping = net["bit_maps"][edges[pair]]
                        self.assertEqual(mapping["primary"]["kind"] == "control", role == "control")
                        self.assertNotIn("alternate", mapping)


if __name__ == "__main__":
    unittest.main()
