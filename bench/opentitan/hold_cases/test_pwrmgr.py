"""Check extraction, endpoint coverage and optional svlens verdicts for both environments."""

import csv
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from extract import HERE, extract, render
from replay import load_results, vectors

RTL = HERE.parent / ".ot-src"


class WitnessTest(unittest.TestCase):
    def test_reject_missing_or_repeated_length(self):
        for text in ("", "# COUNTEREXAMPLE LENGTH: 2\n" * 2):
            with self.subTest(text=text), self.assertRaises(ValueError):
                vectors(text)

    def test_refuse_partial_runs(self):
        with tempfile.TemporaryDirectory() as d:
            file = Path(d) / "formal.csv"
            header, first, _ = (HERE / "expected.csv").read_text().split("\n", 2)
            file.write_text(f"{header}\n{first}\n")
            with self.assertRaises(ValueError):
                load_results(file)


@unittest.skipUnless(RTL.is_dir(), "fetch the pinned OpenTitan sources first")
class PwrmgrTest(unittest.TestCase):
    def test_endpoints(self):
        endpoints, design = extract(RTL)
        with (HERE / "expected.csv").open() as f:
            expected = [(r["register"], r["capture"], int(r["bit"])) for r in csv.DictReader(f)]
        self.assertEqual(endpoints, expected)
        self.assertEqual(len(set(endpoints)), 12)
        self.assertEqual(design.count("prim_pulse_sync i_"), 2)
        self.assertEqual(
            render(design, "open").replace("writable = 1'b1", "writable = !busy"), render(design, "locked")
        )

    @unittest.skipUnless(os.environ.get("SVLENS"), "set SVLENS to the CLI binary")
    def test_reduced_holds(self):
        endpoints, design = extract(RTL)
        expected = {(f"dut.{reg}.q", f"dut.{dest}") for reg, dest, _ in endpoints}
        for mode, status in (("open", "violated"), ("locked", "proven")):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as d:
                rtl = Path(d) / "dut.sv"
                rtl.write_text(render(design, mode))
                p = subprocess.run(
                    [
                        os.environ["SVLENS"],
                        "cdc",
                        "--top",
                        "dut",
                        "--strict",
                        "--format",
                        "json",
                        "-o",
                        d,
                        "-q",
                        rtl,
                    ],
                    capture_output=True,
                    check=False,
                    timeout=30,
                )
                self.assertEqual(p.returncode, 12 if mode == "open" else 0, p.stderr)
                rows = json.loads(Path(d, "cdc_report.json").read_bytes())["crossings"]
                paths = [c for c in rows if c["dest"].startswith("dut.slow_")]
                self.assertCountEqual([(c["source"], c["dest"]) for c in paths], expected)
                for c in paths:
                    self.assertEqual(c["hold_check"]["status"], status, c)
                    if mode == "locked":
                        self.assertEqual(c["sync_type"], "mux_sync", c)


if __name__ == "__main__":
    unittest.main()
