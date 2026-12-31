"""Validate the word-pair labels before scoring any CDC reports."""

import csv
import shutil
import sys
import unittest
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[6]))
from bench.cdc_structural.tasks.bindings.branch_effects import (
    check_index_mutations as mutations,
)
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.words.designs import (
    Sample,
    cases,
)


class WordTests(unittest.TestCase):
    def test_all_pairs_have_frozen_labels(self):
        suite = list(cases())
        self.assertEqual(len({s.name for s in suite}), 16)
        self.assertEqual(len({s.rtl for s in suite}), 16)
        labels = [label for s in suite for label in s.labels]
        self.assertEqual(len({row[:3] for row in labels}), 96)
        self.assertEqual(Counter(row[-1] for row in labels), Counter(raw=67, absent=29))
        with Path(__file__).with_name("labels.csv").open(newline="") as stream:
            self.assertEqual(list(csv.reader(stream)), [list(oracle.FIELDS), *map(list, labels)])

    def test_binary_flips_and_distinct_captures(self):
        for case in cases():
            captures = {v: case.expected(*v) for v in product("01", repeat=3)}
            self.assertTrue(any(q != r for q, r in captures.values()), case.name)
            for i, src in enumerate(case.sources):
                for j, dst in enumerate(oracle.TARGETS):
                    live = any(v[i] == "0" and value[j] != captures[v[:i] + ("1",) + v[i + 1:]][j]
                               for v, value in captures.items())
                    self.assertEqual(live, case.pin_roles[dst][src] != "absent", (case.name, src, dst))

    def test_unknown_selector_and_sequential_copy(self):
        for p in "xz":
            self.assertEqual(Sample("binary").expected(p, "1", "1"), "00")
            self.assertEqual(Sample("shared").expected(p, "1", "1"), "01")
            self.assertEqual(Sample("old_guard").expected(p, "1", "1"), p + "1")
            self.assertEqual(Sample("old_rhs").expected(p, "1", "0"), "00")
            self.assertEqual(Sample("double_copy").expected("1", p, "0"), p + "x")

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("iverilog", "vvp", "yosys")),
                         "Requires Icarus and Yosys with Slang")
    def test_rebinding_guard_and_reordering_writes_change_captures(self):
        for site, old, new, inputs in (
            ("old_guard", "else b[0] = y;", "if (!a[1]) b[0] = y;", "101"),
            ("double_copy", "a[1] = x; b[0] = ~a[1];", "b[0] = ~a[1]; a[1] = x;", "110"),
        ):
            case = Sample(site)
            with self.subTest(site=site), TemporaryDirectory() as tmp:
                cwd = Path(tmp)
                (cwd / "tb.sv").write_text(oracle.testbench())
                before = case.expected(*inputs)
                after = before[0] + "1"
                self.assertNotEqual(before, after)
                for name, rtl, expected in (
                    ("original", case.rtl, before),
                    ("mutant", mutations.edit(case.rtl, old, new), after),
                ):
                    (cwd / f"{name}.sv").write_text(rtl)
                    oracle.run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", f"{name}.sv", "tb.sv")
                    output = oracle.run(cwd, "vvp", "sim").splitlines()
                    self.assertIn(f"{inputs} {inputs} {expected}", output)
                for frontend in ("native", "slang"):
                    mutations.prove(cwd, case, inputs, before, after, frontend)


if __name__ == "__main__":
    unittest.main()
