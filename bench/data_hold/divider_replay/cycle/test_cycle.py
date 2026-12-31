# SPDX-License-Identifier: MIT
"""A state repeat must be qualified by all intervening clock events."""

import unittest
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_cycle as cycle
else:
    import check_cycle as cycle


class CycleTest(unittest.TestCase):
    def setUp(self):
        self.rows = {row["case"]: row for row in cycle.cases()}

    def test_transient_prefix(self):
        self.assertEqual(cycle.repeat(self.rows["cycle"]), (0, 3))
        self.assertEqual(cycle.repeat(self.rows["prefix"]), (1, 3))

    def test_recurrence_needs_divider_level(self):
        late = self.rows["late"]
        self.assertEqual(cycle.repeat(late), (0, 6))
        self.assertEqual(cycle.repeat(dict(late, div="0000000000")), (0, 3))
        self.assertEqual(list(cycle.samples(late))[-1][-2:], (3, 1))

    def test_incomplete_driver_state_is_not_a_cycle(self):
        with self.assertRaises(ValueError):
            cycle.repeat(dict(self.rows["cycle"], div="0000"))

    def test_reject_phantom_load_after_data_has_settled(self):
        row = dict(self.rows["reassert"], loads="2|4|5|6|8")
        with self.assertRaises(ValueError):
            list(cycle.samples(row))

    def test_only_first_edge(self):
        samples = list(cycle.samples(self.rows["once"]))
        self.assertTrue(all(row[3] == 1 and row[-2:] == (0, 0) for row in samples[1:]))

    def test_observe_reassertion_even_between_samples(self):
        rows = list(cycle.samples(self.rows["reassert"]))
        self.assertTrue(all(row[2] == 0 for row in rows))
        self.assertEqual(rows[2][3:], (1, 1, 1, 0))
        self.assertEqual(rows[4][3:], (2, 3, 3, 1))


if __name__ == "__main__":
    unittest.main()
