# SPDX-License-Identifier: MIT
"""Validate the fixed labels independently of any CDC output."""

import tempfile
import unittest
from collections import Counter
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import circuits, score_divider
else:
    import circuits
    import score_divider


class DividerLabels(unittest.TestCase):
    def test_population_and_semantics(self):
        cases = circuits.labels()
        self.assertEqual(set(cases), set(circuits.CASES))
        self.assertEqual(len(cases), 16)
        self.assertEqual(
            Counter((r["pre"], r["settled"]) for r in cases.values()),
            {
                ("changed", "changed"): 5,
                ("no_edge", "no_edge"): 5,
                ("no_load", "no_load"): 2,
                ("ordered", "ordered"): 2,
                ("changed", "no_load"): 1,
                ("no_load", "changed"): 1,
            },
        )
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            for key, row in cases.items():
                self.assertEqual(row["group"] == "order_sensitive", row["pre"] != row["settled"])
                circuits.emit(root, key)
                self.assertIn("wire base = div;", (root / key / "top.sv").read_text())

    def test_driver_and_receiver_clock_events_are_distinct(self):
        name = "one_shot_fall"
        stop = {
            "kind": "internal_clock",
            "register": name + ".stage1",
            "clock": name + ".leaf",
            "event": "negedge",
            "edge": "div falling",
            "driver_register": name + ".div",
            "driver_clock": name + ".p",
            "driver_event": "posedge",
        }
        self.assertEqual(score_divider.driver(name, stop, True), "verified")
        for key, value in (("driver_event", "negedge"), ("clock", name + ".p"), ("folded_gates", 1)):
            with self.assertRaises(ValueError):
                score_divider.driver(name, {**stop, key: value}, True)
        del stop["driver_register"]
        self.assertEqual(score_divider.driver(name, stop, False), "missing")
        with self.assertRaises(ValueError):
            score_divider.driver(name, stop, True)

    def test_replay_requires_correct_reset_phase_and_parent_count(self):
        name = "one_shot_fall"
        meta = {
            "side": "destination",
            "generated_clock": name + ".div",
            "generated_event": "negedge",
            "parent_clock": name + ".p",
            "parent_event": "posedge",
            "reset": name + ".rst_n",
            "reset_active": 0,
            "folded_gates": 0,
            "state_bits": 2,
            "ticks": [{"step": 2, "parent_edges": 1}],
        }
        self.assertEqual(score_divider.replayed(name, meta, 2), "replayed")
        for change in (
            {"ticks": [{"step": 2, "parent_edges": 2}]},
            {"ticks": [{"step": 1, "parent_edges": 1}]},
            {"ticks": []},
            {"generated_event": "posedge"},
            {"parent_clock": name + ".ext"},
            {"reset_active": 1},
            {"state_bits": 1},
        ):
            with self.subTest(change=change), self.assertRaises(ValueError):
                score_divider.replayed(name, {**meta, **change}, 2)

    def test_independent_clock_mutation_is_rejected(self):
        labels = circuits.labels()
        for name, row in labels.items():
            expected = (
                "order_sensitive"
                if row["pre"] != row["settled"]
                else ("matched" if row["settled"] == "changed" else "false_alarm")
            )
            self.assertEqual(score_divider.grade(row, "violated"), expected, name)
        self.assertEqual(score_divider.grade(labels["case_reset"], "unproven"), "unproven")
        self.assertEqual(score_divider.grade(labels["direct_toggle"], "proven"), "miss")
        self.assertEqual(score_divider.grade(labels["same_parent"], "not_checked"), "not_checked")


if __name__ == "__main__":
    unittest.main()
