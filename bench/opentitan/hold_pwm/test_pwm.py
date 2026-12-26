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
    def test_late_write_changes_exactly_the_selected_lane(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            prove(RTL, out)
            with (out / "schedule.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 536)
            self.assertEqual({r["late_write"] for r in rows}, {"changed"})
            self.assertEqual({r["no_write"] for r in rows}, {"held"})
            # Disable the write of a single field. A universal lane proof
            # must now find a counterexample even if all other banks work.
            path = out / "schedule.sv"
            source = path.read_text()
            key = ".cfg_clk_div_we(write_i"
            self.assertIn(key, source)
            path.write_text(source.replace(key, ".cfg_clk_div_we(1'b0"))
            with self.assertRaises(subprocess.CalledProcessError):
                run(out, "schedule")
            self.assertIn(
                "SAT proof finished - model found", (out / "schedule.log").read_text()
            )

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
