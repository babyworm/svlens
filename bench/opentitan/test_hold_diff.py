"""A smaller report alone cannot establish that more transfers are safe."""

import unittest
from collections import Counter

from hold_diff import compare, index


def crossing(source, status, **extra):
    row: dict = dict(
        source=source,
        dest="out",
        rule="Ac_cdc01",
        sync_type="none",
        category="INFO",
        **extra,
    )
    if status:
        row["hold_check"] = {"status": status}
        if status == "unproven":
            row["hold_check"]["step_limit"] = {"phase": "reset"}
    return row


class HoldDiff(unittest.TestCase):
    def test_keep_absent_and_new_endpoints_separate(self):
        first = [
            crossing(src, "unproven")
            for src in ["old", "direct", "unused", "safe", "split"]
        ]
        last = [
            crossing("new", "violated"),
            crossing("direct", None),
            crossing("unused", "proven"),
            crossing("safe", "proven"),
            crossing("split", "conditional"),
        ]
        last[3]["sync_type"] = "mux_sync"
        rows = list(compare(index(first), index(last)))
        self.assertEqual(
            Counter((r["before"], r["after"]) for r in rows),
            Counter(
                [
                    ("missing", "violated"),
                    ("unproven", "missing"),
                    ("unproven", "no_check"),
                    ("unproven", "no_path"),
                    ("unproven", "stable"),
                    ("unproven", "conditional"),
                ]
            ),
        )
        self.assertEqual(sum(r["before_phase"] == "reset" for r in rows), 5)

    def test_another_rule_on_the_same_pair_has_no_hold_check(self):
        check = crossing("a", "unproven")
        structural = crossing("a", None)
        structural["rule"] = "Ac_cdc12"
        self.assertEqual(index([structural, check]), index([check, structural]))
        self.assertEqual(index([structural, check]), index([check]))

    def test_ambiguous_endpoint_cannot_establish_a_proof(self):
        first = [crossing("a", "unproven")]
        last = [crossing("a", "proven"), crossing("a", "unproven")]
        self.assertEqual(next(compare(index(first), index(last)))["after"], "ambiguous")
        self.assertEqual(list(compare(index([crossing("a", None)]), index([]))), [])

    def test_copy_stays_visible_without_counting_as_a_proof(self):
        old = index([crossing("irq", "unproven")])
        new = index([crossing("irq", None, direct_capture=True)])
        self.assertEqual(next(compare(old, new))["after"], "direct")
        gated = index([crossing("irq", "unproven", direct_capture=True)])
        self.assertEqual(next(compare(old, gated))["after"], "unproven")
