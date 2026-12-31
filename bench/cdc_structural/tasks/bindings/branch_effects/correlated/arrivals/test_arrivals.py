"""Distinguish a moving source from a fixed input that enables a pulse."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.arrivals import (
    check_arrivals as arrivals,
)
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.designs import Sample


class ArrivalTests(unittest.TestCase):
    sample = Sample("inline", "closed_high")
    pins = ("p", "p", "u", "d")

    def test_pulse_trigger_and_condition_are_distinct(self):
        # The two copies of p select d only while they disagree.
        table = [(i >> (3 if (i & 3) in (1, 2) else 2)) & 1 for i in range(16)]
        result = arrivals.measure(self.sample, self.pins, table)
        self.assertEqual(result["trigger"], ["p"])
        self.assertEqual(result["condition"], ["d"])
        self.assertEqual(result["orders"], {"p": 128})
        self.assertEqual(result["static"], {"p": 64})
        self.assertEqual(result["zero_controls"], 32)
        self.assertFalse(result["dynamic"])

    def test_two_loads_do_not_imply_a_pulse(self):
        result = arrivals.measure(self.sample, self.pins, [(i >> 2) & 1 for i in range(16)])
        self.assertEqual(result["orders"], {"p": 128})
        self.assertFalse(result["trigger"])
        self.assertFalse(result["condition"])
        self.assertFalse(result["static"])

    def test_multiple_changes_between_distinct_endpoints_are_dynamic(self):
        # Three copies of p disagree twice before settling on the new data.
        sample = Sample("inline", "onehot_1")
        table = [(i >> (3 if (i & 7).bit_count() % 2 else 4)) & 1 for i in range(32)]
        result = arrivals.measure(sample, ("p", "p", "p", "u", "d"), table)
        self.assertEqual(result["orders"], {"p": 384})
        self.assertEqual(result["dynamic"], {"p": 192})
        self.assertFalse(result["trigger"])
        self.assertFalse(result["condition"])
        self.assertFalse(result["static"])

    def test_rejoining_must_recover_every_settled_output(self):
        with self.assertRaisesRegex(ValueError, "settled"):
            arrivals.measure(self.sample, self.pins, [0] * 16)

    def test_a_missing_pin_vector_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "incomplete"):
            arrivals.measure(self.sample, self.pins, [0] * 15)


if __name__ == "__main__":
    unittest.main()
