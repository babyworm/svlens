"""Check the staged labels by edge timing, without RTL tools or svlens."""

import csv
import math
import unittest
from pathlib import Path

PA = 10000


def verdict(possible):
    return "violated" if possible else "proven"


def clock_case(early, pb, ready):
    # With an early request, A changes the payload at PA. The first
    # consume window is (offset + B, offset + 2B), with 0 < offset < B.
    # Backpressure can shift that window by any whole number of B cycles.
    late = early and pb < PA and (ready == "free" or PA < 3 * pb)
    rotations = (PA + pb) // math.gcd(PA, pb)
    return early, PA, pb, ready, rotations, verdict(late)


class LabelTest(unittest.TestCase):
    def check_rows(self, name, header, expected):
        with Path(__file__).with_name(name).open(newline="") as f:
            rows = csv.reader(f)
            self.assertEqual(next(rows), header.split())
            # Multiplicities matter: one duplicate can hide a missing phase.
            self.assertCountEqual(map(tuple, rows), (tuple(map(str, row)) for row in expected))

    def test_samples(self):
        expected = []
        for pb, phase in ((13000, 500), (4000, 1000), (4000, 3000), (2000, 500)):
            for early in (0, 1):
                publish = 0 if early else PA
                # Two synchronizer stages precede the consuming edge.
                first = phase + ((publish - phase) // pb + 1) * pb
                take = first + 2 * pb
                received = int(PA < take)
                hold = "violated" if take - pb < PA < take else "held"
                delivery = "correct" if received else "stale"
                expected.append((early, PA, pb, phase, 1, PA, take - pb, take, received, 1, hold, delivery))
        self.check_rows("samples.csv", "early period_a_ps period_b_ps phase_b_ps sent tx_change_ps "
                        "previous_b_ps take_ps received ack data_hold delivery", expected)

    def test_formal(self):
        expected = []
        for pb, ready in ((13000, "free"), (4000, "free"), (2000, "free"), (2000, "high")):
            for early in (0, 1):
                # A stale read requires consumption before the payload arrives.
                delivery = verdict(early and 2 * pb < PA)
                expected.append((*clock_case(early, pb, ready), delivery))
        self.check_rows("formal.csv", "early period_a_ps period_b_ps ready rotations data_hold delivery", expected)

    def test_sweep(self):
        periods = (2000, 3000, 3200, 3500, 4000, 5000, 6000, 7000, 8000, 9000, 10000, 11000, 13000)
        # B can consume after two complete B periods and a positive phase offset.
        expected = [(*clock_case(1, pb, ready), "reached", verdict(2 * pb < PA))
                    for pb in periods for ready in ("free", "high")]
        self.check_rows("sweep.csv", "early period_a_ps period_b_ps ready rotations data_hold cover delivery", expected)


if __name__ == "__main__":
    unittest.main()
