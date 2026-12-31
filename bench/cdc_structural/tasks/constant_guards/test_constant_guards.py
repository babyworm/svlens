"""An unused arm on one output can be live on its sibling."""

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


class ConstantGuards(unittest.TestCase):
    def test_inventory(self):
        suite = list(cases())
        self.assertEqual(len({c.rtl for c in suite}), 32)
        tables = check.labels(suite)
        self.assertEqual(sum(map(len, tables.values())), 44)
        for state in "01xz":
            arms = tables[Sample("swap", state)]
            self.assertEqual(arms, tables[Sample("swap_if", state)])
            self.assertEqual(arms, tables[Sample("swap_default", state)])
            self.assertEqual([k for k, v in arms.items() if check.live(v)[0]],
                             ["dto" if state == "1" else "dto_b"])

    def test_three_distinct_uses_of_z(self):
        tables = check.labels(list(cases()))
        for form, table in (("if", "0101"), ("case_z", "0011"), ("mux", "0xx1")):
            self.assertEqual(tables[Sample(form, "z")]["dto"], table)

    def test_swapped_outputs(self):
        case = Sample("swap", "1")
        tables = check.labels(list(cases()))[case]
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "top.sv").write_text(case.rtl.replace("here, dto, dto_b", "here, dto_b, dto"))
            with self.assertRaisesRegex(ValueError, "wrong sample"):
                check.replay(path, case, tables)
            with self.assertRaisesRegex(ValueError, "wrong D pin"):
                check.synthesize(path, case, tables, "native")

    def test_unknown_mux_is_not_a_procedural_if(self):
        case = Sample("mux", "z")
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "top.sv").write_text(case.rtl.replace("x = c ? a : b;", "if (c) x = a; else x = b;"))
            with self.assertRaisesRegex(ValueError, "wrong sample"):
                check.replay(path, case, check.labels(cases())[case])

    def test_no_synthesis_of_unknown_guards(self):
        for state in "xz":
            with self.assertRaisesRegex(ValueError, "binary guard"):
                check.synthesize(None, Sample("if", state), {}, "native")


if __name__ == "__main__":
    unittest.main()
