"""Changing the surviving write or captured lane must change the oracle."""

import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.words.designs import (
    Sample as Word,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.toggle_cost.designs import (
    Sample,
    cases,
)


class ToggleCost(unittest.TestCase):
    def test_boundaries(self):
        self.assertEqual(Sample("shared", 0).rtl, Word("shared").rtl)
        self.assertEqual(len({c.rtl for c in cases()}), 23)
        for c in cases():
            self.assertEqual(c.rtl.count(" = ~"), c.count)
            self.assertEqual(c.expected("1", "1", "0"), "10")
            self.assertEqual(c.pin_roles["q"]["u"] == "data", c.site == "live")
            self.assertEqual(c.pin_roles["snapshot"]["t"], "absent")

    def test_inverting_z_loses_impedance_on_the_first_write(self):
        self.assertEqual(Sample("live", 0).expected("0", "0", "z"), "zz")
        for count in (1, 2, 10, 15):
            self.assertEqual(Sample("live", count).expected("0", "0", "z"), "xz")

    def reject(self, case, before, after):
        self.assertIn(before, case.rtl)
        with TemporaryDirectory() as temp:
            work = Path(temp)
            (work / "top.sv").write_text(case.rtl.replace(before, after, 1))
            (work / "tb.sv").write_text(oracle.testbench())
            with self.assertRaisesRegex(ValueError, "expected"):
                oracle.replay(work, case, "top.sv")

    def test_dropped_toggle(self):
        self.reject(Sample("live", 15), "a[1] = ~a[1];", "")

    def test_adjacent_bit(self):
        self.reject(Sample("neighbor", 10), "q <= a[1]", "q <= a[0]")

    def test_swapped_literal(self):
        for site in ("pair", "local"):
            self.reject(Sample(site, 10), "{1'b0, y}", "{y, 1'b0}")

    def test_dropped_clear(self):
        self.reject(Sample("shadow", 10), "a[1] = 1'b0;", "")


if __name__ == "__main__":
    unittest.main()
