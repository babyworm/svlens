"""Mutations of the receiver are failures even with correct pin names."""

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


class GuardedCapture(unittest.TestCase):
    def test_sites_and_labels(self):
        suite = list(cases())
        check_labels.labels(suite)
        self.assertEqual(len(suite), 10)
        self.assertEqual({s.site for s in suite if not s.candidate}, {"remote", "two_data", "single"})

    def test_unknown_selectors_are_not_binary_controls(self):
        for data in ("1", "x", "z"):
            for key in ("x", "z"):
                self.assertEqual(Sample("task_local").expected(data, key), "0")
                self.assertEqual(Sample("mux").expected(data, key), "x")
                self.assertEqual(Sample("inline_case").expected(data, key + "0"), "0")
                self.assertEqual(Sample("mux_case").expected(data, key + "0"), "x")

    def reject(self, site, before, after, error):
        case = Sample(site)
        self.assertIn(before, case.rtl)
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "top.sv").write_text(case.rtl.replace(before, after))
            with self.assertRaisesRegex(ValueError, error):
                check_labels.synthesize(path, case, "native")

    def test_foreign_selector(self):
        self.reject("inline_if", "posedge dst_clk) sel", "posedge src_clk) sel", "unexpected FF or clock at sel")

    def test_missing_stage(self):
        self.reject("task_local", "stage2 <= stage1;", "stage2 <= src;", "proof did fail")

    def test_inverted_polarity(self):
        self.reject("mux", "sel ? src", "!sel ? src", "proof did fail")

    def test_other_reader(self):
        self.reject("inline_if", "endmodule",
                    "logic leaked; always_ff @(posedge dst_clk) leaked <= stage1; endmodule",
                    "extra first-stage loads")


if __name__ == "__main__":
    unittest.main()
