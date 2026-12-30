"""Guard the denominator and edge cases of task copy-out."""

import csv
import shutil
import sys
import unittest
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.words.copyout.check_labels import (
    check_controls,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.copyout.designs import (
    Sample,
    cases,
    controls,
)


class CopyOutTests(unittest.TestCase):
    def test_primary_pairs_exclude_ambiguous_and_history_controls(self):
        suite = list(cases())
        self.assertEqual(len({c.rtl for c in suite}), 9)
        self.assertFalse({c.site for c in suite} & {c.site for c in controls()})
        labels = [row for sample in suite for row in sample.labels]
        self.assertEqual(len({row[:3] for row in labels}), 54)
        self.assertEqual(Counter(row[5] for row in labels), Counter(data=25, control=7, absent=22))
        with Path(__file__).with_name("labels.csv").open(newline="") as stream:
            self.assertEqual(list(csv.reader(stream)), [list(oracle.FIELDS), *map(list, labels)])

    def test_binary_flips_match_labels_and_outputs_are_distinct(self):
        for sample in cases():
            captures = {v: sample.expected(*v) for v in product("01", repeat=3)}
            self.assertTrue(any(q != snap for q, snap in captures.values()), sample.name)
            for j, dst in enumerate(oracle.TARGETS):
                active = {s for i, s in enumerate(sample.sources)
                          if any(v[i] == "0" and value[j] != captures[v[:i] + ("1",) + v[i + 1:]][j]
                                 for v, value in captures.items())}
                self.assertEqual(active, {s for s, role in sample.pin_roles[dst].items() if role != "absent"})

    def test_read_before_copy_and_partial_unknowns(self):
        for p in "01xz":
            self.assertEqual(Sample("out_read").expected(p, "1", "0"), "10")
            self.assertEqual(Sample("inout_local").expected(p, "0", "1"), "01")
        self.assertEqual(Sample("inout_read").expected("x", "1", "0"), "00")
        self.assertEqual(Sample("inout_partial").expected("z", "z", "1"), "zx")

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("iverilog", "vvp", "yosys")),
                         "Requires Icarus and Yosys with Slang")
    def test_unassigned_output_drops_history_but_inout_keeps_it(self):
        with TemporaryDirectory() as tmp:
            traces = check_controls(Path(tmp))
        self.assertEqual(traces["out_unseeded"]["rtl"][2::2], ["x1", "x1"])
        self.assertEqual(traces["inout_unseeded"]["rtl"][2::2], ["11", "01"])


if __name__ == "__main__":
    unittest.main()
