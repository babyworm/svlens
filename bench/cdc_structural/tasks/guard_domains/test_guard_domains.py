"""Selectors on different edges may have the same steady-state truth table."""

import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_labels
    from .designs import Sample, cases
else:
    import check_labels
    from designs import Sample, cases


class GuardDomains(unittest.TestCase):
    def test_labels(self):
        suite = list(cases())
        check_labels.labels(suite)
        self.assertEqual(len({case.name for case in suite}), 21)
        self.assertEqual(len({case.rtl for case in suite}), 21)

    def reject(self, case, before, after, error="wrong FF or clock on sel"):
        self.assertIn(before, case.rtl)
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "top.sv").write_text(case.rtl.replace(before, after))
            with self.assertRaisesRegex(ValueError, "wrong capture"):
                check_labels.replay(path, case)
            with self.assertRaisesRegex(ValueError, error):
                check_labels.pins(path, case, "native")

    def test_wrong_edge(self):
        self.reject(Sample("inline_case", "dst_neg"), "negedge dst_clk", "posedge dst_clk")

    def test_wrong_clock(self):
        self.reject(Sample("task_if", "ctrl_pos"), "posedge ctrl_clk", "posedge dst_clk")

    def test_inverted_wire(self):
        self.reject(Sample("mux", "ctrl_pos", True), "enable = tap", "enable = ~tap", "wrong (selector alias|mux inputs)")

    def test_wrong_fallback(self):
        self.reject(Sample("mux", "dst_pos"), "src : 1'b0", "src : 1'b1", "wrong mux inputs")


if __name__ == "__main__":
    unittest.main()
