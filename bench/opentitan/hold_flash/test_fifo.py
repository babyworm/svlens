"""Check both unreset storage words in each real flash bank."""

import csv
import shutil
import tempfile
import unittest
from pathlib import Path

from flash import FILELIST, prove, storage


class FifoBindingTests(unittest.TestCase):
    def test_separate_clocks_and_reordered_words_are_rejected(self):
        bits = list(range(100, 228))
        cells = {}
        for n in (0, 64):
            pins = {"D": bits[n : n + 64], "Q": bits[n : n + 64], "CLK": [4]}
            ff = {
                "type": "$dff",
                "connections": pins,
                "parameters": {"CLK_POLARITY": "1"},
                "attributes": {"src": "prim_fifo_sync.sv:144.7"},
            }
            cells[bits[n]] = (str(n), ff, 0)
        self.assertEqual(storage(cells, bits)["Q"], bits)
        cells[bits[64]][1]["connections"]["CLK"] = [5]
        with self.assertRaisesRegex(ValueError, "clocks"):
            storage(cells, bits)
        with self.assertRaisesRegex(ValueError, "word"):
            storage(cells, bits[:66] + bits[66:][::-1])


@unittest.skipUnless(
    FILELIST.exists() and shutil.which("yosys"), "requires OpenTitan and Yosys/Slang"
)
class StorageTests(unittest.TestCase):
    def test_both_slots_in_both_banks(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            prove(out, fifo=True)
            with (out / "labels.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 2)
            for bank, row in enumerate(rows):
                self.assertIn(f"gen_flash_cores[{bank}]", row["dest"])
                self.assertTrue(
                    row["dest"].endswith("gen_normal_fifo.gen_depth_gt1.storage")
                )
                self.assertEqual(row["width"], "128")
                self.assertEqual(
                    [row["phase0_diff"], row["phase1_diff"]], ["unsat", "unsat"]
                )
                for slot in (0, 1):
                    self.assertEqual(row[f"early_diff_{slot}"], "sat")
                    self.assertEqual(row[f"load_change_{slot}"], "sat")


if __name__ == "__main__":
    unittest.main()
