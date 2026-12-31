# SPDX-License-Identifier: MIT
"""Keep independent edge orders separate from true negative controls."""

import unittest
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_release as release
else:
    import check_release as release


class ReleaseCases(unittest.TestCase):
    def setUp(self):
        self.cases = {c["case"]: c for c in release.cases()}

    def test_shared_only_changes_the_domain(self):
        free, shared = self.cases["three"], self.cases["shared"]
        self.assertEqual(release.design(free), release.design(shared))
        self.assertEqual(release.sgdc(free).replace("aux -domain AUX", "aux -domain PARENT"),
                         release.sgdc(shared))
        self.assertEqual((free["early_aux"], shared["early_aux"]), ("possible", "impossible"))
        self.assertEqual(free["first_load_p"], shared["first_load_p"])

    def test_reset_polarities(self):
        for case in self.cases.values():
            self.assertIn("mode -value 0", release.sgdc(case))
            self.assertIn(f"-value {case['primary_active']} -async", release.sgdc(case))
            edge = "posedge" if case["local_active"] == "1" else "negedge"
            self.assertEqual(release.design(case).count(edge + " sync2"), 2)

    def test_reject_bad_parent_counts(self):
        replay = {"parent_clock": "clock_controls.p", "parent_event": "posedge",
                  "generated_clock": "clock_controls.div", "generated_event": "posedge",
                  "reset": "clock_controls.rst_n", "reset_active": 0,
                  "release": {"register": "clock_controls.sync2", "active": 0, "parent_edge": 2}}
        hold = {"trace": ["a", "b", "c", "d"], "divider_replay": replay}
        for steps, edges, valid in [([1, 2, 4], [3, 2, 2], True),
                                    ([1, 2, 4], [1, 2, 2], False),
                                    ([1, 2, 4], [3, 3, 2], False),
                                    ([1, 1, 4], [3, 2, 2], False),
                                    ([4], [3], False), ([], [], False)]:
            replay["ticks"] = [{"step": n, "parent_edges": e} for n, e in zip(steps, edges)]
            self.assertEqual(release.valid_ticks(self.cases["third"], hold), valid)

    def test_reset_metadata_and_logical_wave(self):
        replay = {"parent_clock": "clock_controls.p", "parent_event": "posedge",
                  "generated_clock": "clock_controls.div", "generated_event": "posedge",
                  "reset": "clock_controls.rst_n", "reset_active": 0,
                  "release": {"register": "clock_controls.sync2", "active": 1, "parent_edge": 2},
                  "ticks": [{"step": 2, "parent_edges": 3}]}
        hold = {"trace": ["launch", "capture"], "divider_replay": replay}
        high = self.cases["release_high"]
        self.assertTrue(release.valid_ticks(high, hold))
        for case in ("primary_high", "two"):
            self.assertFalse(release.valid_ticks(self.cases[case], hold))
        wave = ("$var integer 32 c parent_edges $end\n$var wire 1 e dest_edge $end\n"
                "$enddefinitions $end\n#0\nb0 c\n0e\n#10\n#20\nb11 c\n1e\n")
        self.assertTrue(release.valid_wave(wave, hold))
        for broken in (wave.replace("b11", "b10"), wave.replace("1e", "0e")):
            self.assertFalse(release.valid_wave(broken, hold))
        replay["release"] = {"register": "clock_controls.sync2", "active": 1, "parent_edge": 1}
        self.assertFalse(release.valid_ticks(high, hold))

    def test_unresolved_shared_is_not_a_true_negative(self):
        rows = [dict(row, status="unproven", ticks="") for row in self.cases.values()]
        self.assertEqual(release.counts(rows)["inconclusive"], 8)
        for row in rows:
            row["status"] = "violated"
            row["ticks"] = "valid"
        counts = release.counts(rows)
        self.assertEqual((counts["unsafe"], counts["shared"], counts["confirmed"]), (2, 1, 5))
        self.assertEqual(release.counts([dict(r, status="proven") for r in rows])["miss"], 6)


if __name__ == "__main__":
    unittest.main()
