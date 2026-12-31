"""A complete set of earlier stores and a single surviving old bit differ."""

import csv
import sys
import unittest
from collections import Counter
from itertools import product
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.tasks.temporary_coverage.designs import Sample, cases


class CoverageTests(unittest.TestCase):
    def test_labels_count_state_before_the_receiving_edge(self):
        suite = list(cases())
        self.assertEqual(len({c.rtl for c in suite}), 12)
        self.assertEqual(Counter(c.cause for c in suite), Counter(complete=6, guard=2, early_read=2, hole=2))
        with Path(__file__).with_name("labels.csv").open(newline="") as stream:
            self.assertEqual(list(csv.reader(stream)), [["case", "cause", "word", "held_bit"],
                                                        *[list(row) for c in suite for row in c.labels]])

    def test_one_previous_bit_is_necessary_exactly_when_labeled(self):
        for case in cases():
            differences = {tuple(v) for v in product("01", repeat=3)
                           if case.expected("0", *v) != case.expected("1", *v)}
            self.assertEqual(case.required, {"a"} if differences else set(), case.name)
            self.assertEqual(len(differences), {"complete": 0, "guard": 4}.get(case.cause, 8))
            self.assertEqual(case.held_bit is not None, bool(differences))

    def test_only_a_definite_one_enables_the_partial_write(self):
        guarded = Sample("guard_task")
        for unknown in "xz":
            self.assertEqual(guarded.expected("1", unknown, "0", "0"), "01")
            self.assertEqual(guarded.expected(unknown, "1", "1", "0"), "01")

    def test_hole_names_the_declared_high_bit_in_both_directions(self):
        self.assertEqual(Sample("overlap_hole_task").held_bit, "a[2]")
        self.assertEqual(Sample("reverse_hole_task").held_bit, "a[0]")


if __name__ == "__main__":
    unittest.main()
