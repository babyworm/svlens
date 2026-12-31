"""Sweep the early request using the same fixed-clock assumptions as formal.py.

    python3 -B sweep.py | diff -u sweep.csv -
    DATA_HOLD_SWEEP=1 python3 -B -m unittest test_sweep -v

PDR checks data-hold and delivery independently. Both proof runs require
a cover witness for an accepted and consumed 1 within 36 steps.
No simultaneous edges, jitter or eventual delivery guarantee are included.
"""

import csv
import sys
import tempfile
from pathlib import Path

if __package__:
    from . import formal
else:
    import formal


def run(out):
    # The two fractional periods straddle the A/3 boundary for always-ready B.
    periods = (2000, 3000, 3200, 3500, 4000, 5000, 6000, 7000, 8000, 9000, 10000, 11000, 13000)
    rows = []
    for pb in periods:
        word = formal.schedule(10000, pb)
        for ready in ("free", "high"):
            hold = formal.prove(out / f"{pb}_{ready}", "data_hold", word, "1", ready)
            delivery = formal.prove(out / f"{pb}_{ready}_delivery", "delivery", word, "1", ready)
            # Both proofs reject a missing traffic witness before returning.
            rows.append({"early": "1", "period_a_ps": "10000", "period_b_ps": str(pb),
                         "ready": ready, "rotations": str(len(word)), "data_hold": hold,
                         "cover": "reached", "delivery": delivery})
    return rows


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        records = run(Path(tmp))
    writer = csv.DictWriter(sys.stdout, list(records[0]), lineterminator="\n")
    writer.writeheader()
    writer.writerows(records)
