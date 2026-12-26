"""Require complete bit coverage and a counterexample to a swapped first stage."""

import csv
import shutil
import subprocess
import tempfile
import unittest
from collections import Counter
from pathlib import Path

from prove_pwm import RTL, prove, run


@unittest.skipUnless(
    RTL.is_dir() and shutil.which("yosys"), "requires OpenTitan and Yosys with Slang"
)
class PwmTest(unittest.TestCase):
    def test_first_stage(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            prove(RTL, out)
            with (out / "bits.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 536)
            for key in ("source", "dest"):
                self.assertEqual(len({(r[key], r[key + "_bit"]) for r in rows}), 536)
            widths = Counter(r["source"] for r in rows)
            self.assertEqual(Counter(widths.values()), {1: 25, 4: 1, 16: 30, 27: 1})
            self.assertEqual(len({r["dest"] for r in rows}), 7)

            # A second-stage tap reads stale data at the first capture edge.
            path = out / "dut.sv"
            path.write_text(
                path.read_text().replace(
                    "u_common_sync1.u_sync_1.q_o", "u_common_sync1.u_sync_2.q_o"
                )
            )
            with self.assertRaises(subprocess.CalledProcessError):
                run(out)
            self.assertIn(
                "SAT proof finished - model found", (out / "check.log").read_text()
            )


if __name__ == "__main__":
    unittest.main()
