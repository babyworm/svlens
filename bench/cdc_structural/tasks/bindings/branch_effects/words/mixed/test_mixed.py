"""Pin the mixed task-effect labels and changes in assignment order."""

import csv
import shutil
import sys
import unittest
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import (
    check_index_mutations as mutations,
)
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.words.mixed.designs import (
    Sample,
    cases,
    controls,
)


class MixedTests(unittest.TestCase):
    def test_labels_cover_the_architectural_pairs_only(self):
        suite = list(cases())
        self.assertEqual(len({sample.rtl for sample in suite}), 14)
        self.assertFalse({s.site for s in suite} & {s.site for s in controls()})
        labels = [row for sample in suite for row in sample.labels]
        self.assertEqual(len({row[:3] for row in labels}), 84)
        self.assertEqual(Counter(row[5] for row in labels), Counter(data=29, control=3, absent=52))
        with Path(__file__).with_name("labels.csv").open(newline="") as stream:
            self.assertEqual(list(csv.reader(stream)), [list(oracle.FIELDS), *map(list, labels)])

    def test_binary_changes_reach_exactly_the_labeled_destinations(self):
        for case in cases():
            vectors = {v: case.expected(*v) for v in product("01", repeat=3)}
            self.assertTrue(any(q != s for q, s in vectors.values()), case.name)
            for j, dst in enumerate(oracle.TARGETS):
                active = {src for i, src in enumerate(case.sources)
                          if any(v[i] == "0" and row[j] != vectors[v[:i] + ("1",) + v[i + 1:]][j]
                                 for v, row in vectors.items())}
                self.assertEqual(active, {s for s, role in case.pin_roles[dst].items() if role != "absent"})

    def test_guarded_read_moves_across_the_module_assignment(self):
        self.assertEqual(Sample("before_guard").expected("1", "0", "1"), "10")
        self.assertEqual(Sample("after_guard").expected("1", "0", "1"), "11")
        for selector in "xz":
            self.assertEqual(Sample("guard").expected("1", "0", selector), "00")
            self.assertEqual(Sample("after_guard").expected("1", "0", selector), "10")

    def test_result_is_copied_after_the_last_body_write(self):
        for p, t, u in product("01xz", repeat=3):
            for site in ("same", "same_late"):
                self.assertEqual(Sample(site).expected(p, t, u), p + u)
            self.assertEqual(Sample("same_snapshot").expected(p, t, u), u + p)
            self.assertEqual(Sample("same_inout").expected(p, t, u), u + t)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("iverilog", "vvp", "yosys")),
                         "Requires Icarus and Yosys with Slang")
    def test_both_readers_detect_a_deleted_or_reordered_module_write(self):
        for first, second in (("chained", "control"), ("before_guard", "after_guard")):
            with self.subTest(site=first), TemporaryDirectory() as tmp:
                cwd = Path(tmp)
                original, mutant = Sample(first), Sample(second)
                bits = "101"
                before, after = original.expected(*bits), mutant.expected(*bits)
                self.assertNotEqual(before, after)
                (cwd / "tb.sv").write_text(oracle.testbench())
                for name, sample in (("original.sv", original), ("mutant.sv", mutant)):
                    (cwd / name).write_text(sample.rtl)
                    self.assertEqual(oracle.replay(cwd, sample, name), 0)
                for frontend in ("native", "slang"):
                    mutations.prove(cwd, original, bits, before, after, frontend)


if __name__ == "__main__":
    unittest.main()
