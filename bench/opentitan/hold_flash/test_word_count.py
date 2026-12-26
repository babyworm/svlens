"""Check that live host requests cannot change the word counter at this edge."""

import csv
import shutil
import tempfile
import unittest
from pathlib import Path

from flash import FILELIST
from word_count import prove


@unittest.skipUnless(
    FILELIST.exists() and shutil.which("yosys"), "requires OpenTitan and Yosys/Slang"
)
class WordCountTest(unittest.TestCase):
    def test_guard_and_controls(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            prove(out)
            with (out / "labels.csv").open() as stream:
                (row,) = csv.DictReader(stream)
            self.assertEqual(row["source"], "top_earlgrey.u_rv_timer.gen_harts[0].u_intr_hw.gen_flop_intr_output.intr_o")
            self.assertEqual(row["dest"], "top_earlgrey.u_flash_ctrl.u_flash_hw_if.word_cnt")
            self.assertEqual(row["width"], "10")
            self.assertEqual(row["edge_diff"], "unsat")
            for control in ("advance", "clear", "bypass"):
                self.assertEqual(row[control], "sat")


if __name__ == "__main__":
    unittest.main()
