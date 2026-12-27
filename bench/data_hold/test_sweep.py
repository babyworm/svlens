"""Set DATA_HOLD_SWEEP=1 to rerun all proofs. The CSV check needs only Python."""

import csv
import math
import os
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import sweep
else:
    import sweep


def labels():
    with Path(__file__).with_name("sweep.csv").open() as f:
        return list(csv.DictReader(f))


class SweepTest(unittest.TestCase):
    def test_hold_and_delivery_can_disagree(self):
        rows = labels()
        self.assertEqual([int(r["period_b_ps"]) for r in rows
                          if r["data_hold"] == "proven" and r.get("delivery") == "violated"],
                         [2000, 3000, 3200])
        # At the 2B=A boundary the earliest possible take is strictly after publication.
        for row in rows:
            if row["period_b_ps"] == "5000":
                self.assertEqual((row["data_hold"], row["delivery"]), ("violated", "proven"))

    def test_timing_window(self):
        expected = [(pb, ready) for pb in (2000, 3000, 3200, 3500, 4000, 5000, 6000,
                                          7000, 8000, 9000, 10000, 11000, 13000)
                    for ready in ("free", "high")]
        rows = labels()
        self.assertEqual([(int(r["period_b_ps"]), r["ready"]) for r in rows], expected)
        for row in rows:
            pa, pb = int(row["period_a_ps"]), int(row["period_b_ps"])
            with self.subTest(pb=pb, ready=row["ready"]):
                self.assertEqual((pa, row["early"]), (10000, "1"))
                self.assertEqual(int(row["rotations"]), (pa + pb) // math.gcd(pa, pb))
                self.assertEqual(row["cover"], "reached")
                # The first consume window is (delta+B, delta+2B), 0 < delta < B.
                # Backpressure can move both endpoints later by whole B cycles.
                can_change = pb < pa and (row["ready"] == "free" or pa < 3 * pb)
                self.assertEqual(row["data_hold"], "violated" if can_change else "proven")

    @unittest.skipUnless(os.getenv("DATA_HOLD_SWEEP") == "1", "optional PDR sweep")
    def test_pdr(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(sweep.run(Path(tmp)), labels())
