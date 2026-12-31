"""Reject a plausible-looking pulse unless the published order reproduces it."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.arrivals import (
    score_probes as probes,
)
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.designs import Sample


class ProbeTests(unittest.TestCase):
    case = Sample("inline", "closed_high")

    def setUp(self):
        self.pulse: dict = {
            "trigger": "top.p", "source_bit": "top.d", "dest_bit": "top.snapshot", "role": "condition",
            "order": [1, 2], "d": "101", "flipped_d": "111",
            "expression": "(((top.a0 & @1) & (top.a1 & ~@2)) ? top.d : top.u)",
            "fixed_inputs": [{"signal": f"top.{k}", "value": int(k != "d")} for k in ("a0", "a1", "d", "u")],
        }

    def test_replay_checks_held_values_and_each_step(self):
        probes.replay(self.case, "d", self.pulse)
        for fields in ({"order": [2, 1]}, {"order": [2, 2]}, {"d": "111"}, {"flipped_d": "101"},
                       {"trigger": "top.a0"}, {"role": "trigger"}, {"dest_bit": "top.q"},
                       {"expression": "(top.d ? @1 : top.u)"}, {"expression": "unsupported"},
                       {"fixed_inputs": self.pulse["fixed_inputs"][:-1]}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                probes.replay(self.case, "d", dict(self.pulse, **fields))

    def test_order_match_requires_the_same_held_input_experiment(self):
        levels = {"d": 0, "u": 1, "a0": 1, "a1": 1}
        ref: dict = {"cuts": [[[], s] for s in ["p", "p", "d", "u"]]}
        ref["table"] = [(i >> (2 if i & 3 == 2 else 3)) & 1 for i in range(16)]
        self.assertEqual(probes.match(self.pulse, levels, ref), (1, 0))
        ref["table"][14] = 0
        self.assertIsNone(probes.match(self.pulse, levels, ref))

    def test_a_matching_trace_with_wrong_coherent_endpoints_fails(self):
        changed = self.pulse["expression"].replace("top.u)", "(top.u & top.a1))")
        with self.assertRaisesRegex(ValueError, "settled"):
            probes.replay(self.case, "d", dict(self.pulse, expression=changed))


if __name__ == "__main__":
    unittest.main()
