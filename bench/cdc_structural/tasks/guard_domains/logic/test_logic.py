"""Small mutations that must disagree with the public structural labels."""

import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_labels as check
    from .designs import Sample, cases
else:
    import check_labels as check
    from designs import Sample, cases


class SelectorLogic(unittest.TestCase):
    def test_inventory(self):
        suite = list(cases())
        self.assertEqual(len({c.name for c in suite}), 196)
        self.assertEqual(len({c.rtl for c in suite}), 196)
        self.assertEqual(set(check.labels()), {c.kind for c in suite})

    def reject(self, case, before, after, error):
        self.assertIn(before, case.rtl)
        with TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "top.sv").write_text(case.rtl.replace(before, after))
            with self.assertRaisesRegex(ValueError, error):
                check.verify_case(work, case, check.labels()[case.kind], "native")

    def test_wrong_selector_edge(self):
        self.reject(Sample("inline_if", "opposite_inv", True), "negedge dst_clk",
                    "posedge dst_clk", "wrong clock on sel")

    def test_dropped_input(self):
        self.reject(Sample("task_case", "mixed_input", True), "sel & sel_i", "sel", "proof did fail")

    def test_a_disabled_leg_can_still_be_named(self):
        self.reject(Sample("inline_if", "masked_and", True), "other & '0", "other & '1", "proof did fail")

    def test_absorption_needs_the_same_selector_on_both_legs(self):
        self.reject(Sample("inline_if", "absorbed", True), "sel & other", "~sel & other", "proof did fail")

    def test_one_live_bit_cannot_be_dropped(self):
        self.reject(Sample("inline_case", "low_bit"), "other & 1'b1", "other & 1'b0", "proof did fail")

    def test_wrong_constant(self):
        self.reject(Sample("mux", "off"), "1'b0 ?", "1'b1 ?", "expected a constant zero")

    def test_async_reset_event(self):
        self.reject(Sample("task_if", "async_reset"), " or negedge mode_i", "", "wrong async reset")


if __name__ == "__main__":
    unittest.main()
