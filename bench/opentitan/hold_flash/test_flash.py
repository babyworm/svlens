"""Check both timer-to-bank bindings, negative results and positive controls."""

import csv
import shutil
import tempfile
import unittest
from pathlib import Path

from flash import FILELIST, candidate, cone, prove


class ConeTests(unittest.TestCase):
    def test_timer_cannot_be_a_cut_register(self):
        # Inject the source FF into the data or clock cone after the live cut.
        drivers = {3: ("timer", {"type": "$aldff"}, 0)}
        with self.assertRaisesRegex(ValueError, "timer"):
            cone(drivers, set(), [3], 3)

    def test_buffer_lanes(self):
        packed = {
            "type": "$buf",
            "connections": {"A": [2, 3], "Y": [5, 6]},
            "parameters": {"WIDTH": "10"},
        }
        drivers = {5: ("p", packed, 0), 6: ("p", packed, 1)}
        self.assertTrue(candidate(drivers, [6], 3))
        self.assertFalse(candidate(drivers, [5], 3))
        cells, _ = cone(drivers, {2}, [5], 3)
        self.assertEqual(cells["p"]["connections"], {"A": [2], "Y": [5]})
        with self.assertRaisesRegex(ValueError, "timer"):
            cone(drivers, {2}, [6], 3)

    def test_unresolved_driver(self):
        with self.assertRaisesRegex(ValueError, "driver"):
            cone({}, set(), [4], 3)

    @unittest.skipUnless(
        FILELIST.exists() and shutil.which("yosys"),
        "requires OpenTitan and Yosys/Slang",
    )
    def test_both_banks(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            prove(out)
            with (out / "labels.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 2)
            for bank, r in enumerate(rows):
                self.assertIn(f"gen_flash_cores[{bank}]", r["dest"])
                self.assertIn("gen_flop_intr_output.intr_o", r["source"])
                self.assertEqual(
                    [
                        r["phase0_diff"],
                        r["phase1_diff"],
                        r["early_diff"],
                        r["load_change"],
                    ],
                    ["unsat", "unsat", "sat", "sat"],
                )
            with self.assertRaises(FileNotFoundError):
                prove(out, out / "missing.f")
            self.assertFalse((out / "labels.csv").exists())


if __name__ == "__main__":
    unittest.main()
