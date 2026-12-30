"""Pin and trace mutations must break the claimed stage count."""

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


class StageOrder(unittest.TestCase):
    def test_labels(self):
        suite = list(cases())
        check.labels(suite)
        self.assertEqual(len({case.name for case in suite}), 12)
        self.assertEqual(sum(case.stages == 1 for case in suite), 4)

    def test_nonblocking_both_orders(self):
        for guarded in (False, True):
            for order in ("write_first", "read_first"):
                self.assertEqual(Sample("nba", order, guarded).stages, 2)

    def test_crossed_orders(self):
        for form in ("blocking", "copyout"):
            for guarded in (False, True):
                for order, other in (("read_first", "write_first"), ("write_first", "read_first")):
                    with self.subTest(form=form, order=order, guarded=guarded), TemporaryDirectory() as tmp:
                        path = Path(tmp)
                        case = Sample(form, order, guarded)
                        (path / "top.sv").write_text(Sample(form, other, guarded).rtl)
                        with self.assertRaisesRegex(ValueError, "wrong capture"):
                            check.replay(path, case)
                        with self.assertRaisesRegex(ValueError, "wrong predecessor"):
                            check.synthesize(path, case, "native")
                        with self.assertRaises(ValueError):
                            check.induct(path, case)
                        status = (path / "history" / "status").read_text().split()[0]
                        self.assertEqual(status, "FAIL")

    def test_inverted_selector(self):
        case = Sample("copyout", "write_first", True)
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "top.sv").write_text(case.rtl.replace("if (en)", "if (!en)"))
            with self.assertRaisesRegex(ValueError, "wrong capture"):
                check.replay(path, case)
            with self.assertRaisesRegex(ValueError, "proof did fail"):
                check.synthesize(path, case, "native")

    def test_selector_clock(self):
        case = Sample("blocking", "read_first", True)
        with TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "top.sv").write_text(case.rtl.replace("dst_clk) sel", "src_clk) sel"))
            with self.assertRaisesRegex(ValueError, "wrong FF or clock on sel"):
                check.synthesize(path, case, "native")


if __name__ == "__main__":
    unittest.main()
