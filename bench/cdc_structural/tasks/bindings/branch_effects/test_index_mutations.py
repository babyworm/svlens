"""Exercise mutation guards without an EDA installation."""

import unittest
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_index_mutations as checks
else:
    import check_index_mutations as checks


class IndexMutationTests(unittest.TestCase):
    def test_each_mutation_changes_one_existing_fixture(self):
        suite = list(checks.mutations())
        self.assertEqual(len(suite), 11)
        self.assertEqual(len({name for name, _, _ in suite}), len(suite))
        self.assertEqual(len({case.name for _, case, _ in suite}), 10)
        for _, case, changed in suite:
            self.assertNotEqual(case.rtl, changed)

    def test_stale_or_ambiguous_edits_fail(self):
        for rtl in ("x", "yy"):
            with self.assertRaises(ValueError):
                checks.edit(rtl, "y", "z")

    def test_swapping_bits_can_preserve_both_dependencies(self):
        case = checks.LocalIndex("direct", 1)
        original = {v: case.expected(*v) for v in checks.BINARY}
        reverse = {v: case.expected(*(v[:4] + v[5] + v[4])) for v in checks.BINARY}
        self.assertEqual((original["000101"], reverse["000101"]), ("10", "11"))
        self.assertEqual(checks.dependencies(case, original), checks.dependencies(case, reverse))
        bypass = {v: v[3] * 2 for v in checks.BINARY}
        self.assertNotEqual(checks.dependencies(case, original), checks.dependencies(case, bypass))

    def test_failed_or_incomplete_runs_cannot_count_as_rejections(self):
        ok, fail = checks.SUCCESS, checks.FAIL
        checks.check_proofs(f"{ok}\n{fail}\n{ok}")
        for log in ("", "ERROR: parse failed", fail, f"{ok}\n{ok}\n{fail}"):
            with self.assertRaises(ValueError):
                checks.check_proofs(log)


if __name__ == "__main__":
    unittest.main()
