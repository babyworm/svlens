"""Negative controls for the staged delivery counterexample replay."""

import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import replay_delivery as replay
else:
    import replay_delivery as replay


def stale():
    return [
        {"edge": "S", "inputs": {"staged.send": 1, "staged.d": 1},
         "accept": True, "take": False, "sent": "1", "received": "0", "expected": ""},
        *[{"edge": "D", "inputs": {}, "accept": False, "take": i == 2,
           "sent": "0", "received": "0", "expected": "1"} for i in range(3)],
    ]


class DeliveryReplayTest(unittest.TestCase):
    def test_clock_order(self):
        times = replay.edge_times(10000, 2000, "DSDDDDDS")
        self.assertEqual(times[7] - times[1], 10000)
        self.assertEqual(times[2] - times[0], 2000)
        with self.assertRaises(ValueError):
            replay.edge_times(10000, 13000, "SDDSD")

    def test_strict_reports(self):
        row = {"rule": "Data_delivery", "delivery_check": {"status": "violated", "failure": "mismatch",
                                                            "trace": stale()}}
        self.assertEqual(replay.witness([row], "violated"), stale())
        for rows in ([], [row, row], [{"rule": "Data_delivery", "delivery_check": {"status": "unproven"}}],
                     [{"rule": "Data_delivery", "delivery_check": {"status": "violated", "trace": []}}]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                replay.witness(rows, "violated")

    def test_stale_capture(self):
        samples = ["1 0 1 0", "0 0 0 0", "0 0 0 0", "0 1 0 0"]
        replay.check_samples(stale(), samples)
        for field, bad in (("expected", "0"), ("received", "1"), ("take", False), ("sent", "1")):
            trace = stale()
            trace[-1][field] = bad
            with self.subTest(field=field), self.assertRaises(ValueError):
                replay.check_samples(trace, samples)
        with self.assertRaises(ValueError):
            replay.check_samples(stale(), samples[:-1])
        with self.assertRaises(ValueError):
            replay.check_samples(stale()[:-1], samples[:-1])

    def test_reject_ignored_stimuli(self):
        row = {"period_a_ps": "10000", "period_b_ps": "2000", "ready": "high"}
        with tempfile.TemporaryDirectory() as tmp:
            for name, value in (("staged.rst_n", 0), ("unknown", 1)):
                trace = stale()
                trace[0]["inputs"][name] = value
                with self.subTest(name=name), self.assertRaises(ValueError):
                    replay.replay(Path(tmp, "unused"), Path(tmp), row, trace, None)

    @unittest.skipUnless(shutil.which("verilator"), "requires Verilator with --timing")
    def test_rtl_replay(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            sim = replay.build(p)
            row = {"period_a_ps": "10000", "period_b_ps": "2000", "ready": "high"}
            replay.replay(sim, p, row, stale(), p)
            self.assertIn("data_b", (p / "staged-2000-high.vcd").read_text())
            # The same sparse trace has no take when ready defaults to zero.
            row["ready"] = "free"
            with self.assertRaises(ValueError):
                replay.replay(sim, p, row, stale(), None)
            trace = stale()
            trace[-1]["inputs"]["staged.ready"] = 1
            replay.replay(sim, p, row, trace, None)
