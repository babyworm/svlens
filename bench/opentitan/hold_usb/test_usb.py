"""Distinguish an impossible same-edge path from later effects on the USB transmitter."""

import csv
import os
import shutil
import tempfile
import unittest
from pathlib import Path

from prove import OT, prove


@unittest.skipUnless(OT.is_dir(), "fetch the pinned OpenTitan checkout")
class UsbTests(unittest.TestCase):
    @unittest.skipUnless(
        shutil.which(os.getenv("YOSYS", "yosys")), "requires Yosys with slang"
    )
    def test_phase_gate_blocks_only_the_first_capture(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            prove(OT, out, os.getenv("YOSYS", "yosys"))
            with (out / "labels.csv").open() as f:
                observed = [
                    (
                        r["variant"],
                        r["same_edge_dependence"],
                        r["start_323"],
                        r["captured_324"],
                        r["captured_325"],
                    )
                    for r in csv.DictReader(f)
                ]
            self.assertEqual(
                observed,
                [
                    ("original", "unsat", "10", "00", "01"),
                    ("omit_bit_strobe", "sat", "10", "01", "01"),
                ],
            )


if __name__ == "__main__":
    unittest.main()
