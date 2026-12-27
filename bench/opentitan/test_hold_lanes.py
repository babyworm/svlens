"""Do not let missing or duplicated lanes improve the coverage score."""

import unittest
from collections import Counter

from hold_lanes import compare_lanes, references


class CaptureLanes(unittest.TestCase):
    def test_reference_slots_include_one_zero_fill(self):
        labels = references()
        self.assertEqual(len(labels), 6)
        lanes = [item for group in labels.values() for item in group]
        self.assertEqual(Counter(item[2] for item in lanes), {True: 127, False: 4})
        slots = [item[1] for item in lanes if item[2]]
        self.assertEqual(set(slots), {f"[{i // 32}][{i % 32}]" for i in range(128) if i != 64})

    def test_missing_is_not_a_correct_negative(self):
        labels = {("a", "b"): [("[0]", "[2]", True), ("[1]", "[3]", True)]}
        lane = {"source_select": "[1]", "dest_select": "[3]", "guarded": True}

        def compare(*lanes):
            rows = [{"source": "a", "dest": "b", "hold_check": {"copy_lanes": lanes}}]
            return Counter(r["result"] for r in compare_lanes(labels, rows))

        self.assertEqual(compare(), {"missing": 2})
        self.assertEqual(compare(lane, lane), {"missing": 1, "extra": 1, "match": 1})
        self.assertEqual(compare(dict(lane, guarded=False)), {"missing": 2, "extra": 1})
        self.assertEqual(compare(lane, dict(lane, source_select="[0]", dest_select="[2]")), {"match": 2})
        self.assertEqual(len(list(compare_lanes(labels, []))), 2)

    def test_competing_checks_cannot_be_spliced(self):
        labels = {("x", "y"): [("", "", False)]}
        row = {"source": "x", "dest": "y", "hold_check": {"copy_lanes": []}}
        with self.assertRaises(ValueError):
            list(compare_lanes(labels, [row, row]))
