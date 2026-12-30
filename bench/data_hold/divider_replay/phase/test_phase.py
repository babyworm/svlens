# SPDX-License-Identifier: MIT
"""Test the timing table and classifications without a tool binary."""

import unittest
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_phase as phase
else:
    import check_phase as phase


class PhaseTests(unittest.TestCase):
    def test_schedules_and_clock_contracts(self):
        rows = phase.cases()
        self.assertEqual(len(rows), 12)
        for row in rows:
            s, p = phase.starts(row)
            expected = (p + 20, s) if row["divider"] == "source" else (s + 10, p)
            self.assertEqual((int(row["change_ns"]), int(row["capture_ns"])), expected)
            self.assertEqual(int(row["sample"]), 3 if expected[0] < expected[1] else 0)
            self.assertEqual(row["domain"] == "shared", p == s)
            other = dict(row, domain="independent")
            self.assertEqual(phase.sgdc(row).replace("p -domain A", "p -domain B"), phase.sgdc(other))

    def test_an_unsafe_promotion_is_different_from_an_unresolved_case(self):
        rows = phase.cases()
        for status, key, count in (("unproven", "inconclusive", 12), ("violated", "unsafe", 6),
                                   ("proven", "miss", 6), ("missing", "missing", 12)):
            result = phase.counts([dict(r, status=status) for r in rows])
            self.assertEqual(result[key], count)
        results = [dict(r, status="unproven" if r["domain"] == "shared" and not int(r["gates"])
                        else "violated") for r in rows]
        self.assertEqual(phase.counts(results)["unsafe"], 4)
        self.assertEqual(phase.counts(results)["inconclusive"], 2)
        self.assertEqual(phase.counts(results)["confirmed"], 6)


if __name__ == "__main__":
    unittest.main()
