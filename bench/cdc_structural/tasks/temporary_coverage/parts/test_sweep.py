"""Compare the mask oracle to generated RTL and check that no geometry is missing."""

import shutil
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.temporary_coverage.parts import sweep


class ReadMasks(unittest.TestCase):
    def test_full_three_bit_matrix(self):
        cases = list(sweep.cases())
        self.assertEqual(len(cases), 546)
        self.assertEqual(len({c.name for c in cases}), len(cases))
        self.assertEqual(len({c.rtl for c in cases}), len(cases))
        self.assertEqual(sum(c.held != 0 for c in cases), 360)
        for case in cases:
            # A one-bit change in either word must reach q exactly on the marked lanes.
            for bit in (1, 2, 4):
                self.assertEqual(case.expected(bit, 0), int(bool(case.held & bit)))
                self.assertEqual(case.expected(0, bit), int(bool(case.read & case.write & bit)))

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"), "Requires Icarus")
    def test_arbitrary_old_and_current_words(self):
        with TemporaryDirectory() as tmp:
            self.assertEqual(sweep.replay(Path(tmp), list(sweep.cases())), 546 * 64)


if __name__ == "__main__":
    unittest.main()
