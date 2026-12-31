"""Reading or writing the wrong lane must change the oracle."""

import sys
import unittest
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.check_dynamic_index import (
    testbench,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.runtime_read.designs import (
    SOURCES,
    Sample,
)

VECTORS = tuple(map("".join, product("01", repeat=len(SOURCES))))


class RuntimeRead(unittest.TestCase):
    def replay(self, rtl, case):
        with TemporaryDirectory() as temp:
            work = Path(temp)
            (work / "top.sv").write_text(rtl)
            (work / "tb.sv").write_text(testbench(len(SOURCES), len(VECTORS), "inputs.mem"))
            (work / "inputs.mem").write_text("\n".join(VECTORS) + "\n")
            return oracle.replay_differences(work, case, "top.sv", SOURCES, VECTORS, VECTORS)

    def test_wrong_lane(self):
        for site, before, after in (
            ("entry", "a[idx]", "a[idx ^ 2'd1]"),
            ("written", "a[1] = c;", ""),
            ("cleared", "a[3] = 1'b0;", ""),
            ("local", "w[1] = w[idx];", "w[1] = w[1];"),
            ("store", "a[1] = a[idx];", "a[idx] = a[1];"),
            ("branch", "if (c) ", ""),
            ("up", "+:", "-:"),
            ("down", "1'b1, idx[0]", "1'b0, idx[0]"),
        ):
            case = Sample(site)
            with self.subTest(site=site):
                self.assertEqual(self.replay(case.rtl, case), [])
                self.assertIn(before, case.rtl)
                with self.assertRaisesRegex(ValueError, "expected"):
                    self.replay(case.rtl.replace(before, after, 1), case)


if __name__ == "__main__":
    unittest.main()
