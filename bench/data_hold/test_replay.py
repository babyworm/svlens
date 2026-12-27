"""Compare the two RTL variants edge by edge against fixed sample labels."""

import csv
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


@unittest.skipUnless(shutil.which("verilator"), "requires Verilator with --timing")
class ReplayTest(unittest.TestCase):
    def test_registered_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(["verilator", "--binary", "--timing", "--trace", "-j", "4", "--top", "replay_gate",
                            "--timescale", "1ps/1ps", HERE / "registered_gate.sv", HERE / "replay_gate.sv"],
                           cwd=tmp, check=True, stdout=subprocess.DEVNULL, timeout=120)
            trace = subprocess.check_output(["obj_dir/Vreplay_gate"], cwd=tmp, text=True, timeout=15)
            self.assertIn("data-hold violation reproduced", trace)

    def test_samples(self):
        with (HERE / "samples.csv").open() as f:
            samples = list(csv.DictReader(f))
        self.assertEqual(len(samples), 8)
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run(["verilator", "--binary", "--timing", "--trace", "-j", "4", "--top", "replay",
                            "--timescale", "1ps/1ps", HERE / "staged.sv", HERE / "replay.sv"],
                           cwd=tmp, check=True, stdout=subprocess.DEVNULL)
            for row in samples:
                with self.subTest(row=row):
                    args = [f"+{name}={row[name]}" for name in ("period_a_ps", "period_b_ps", "phase_b_ps")]
                    trace = subprocess.check_output(["obj_dir/Vreplay", *args], cwd=tmp, text=True)
                    self.check_edges(row, trace)

    def check_edges(self, row, trace):
        last_b = None
        sent, changes, takes = [], [], []
        tx = rx = 0
        for line in trace.splitlines():
            if not line.startswith(f"edge {row['early']} "):
                continue
            t, launch, accepted, d, take, new_tx, new_rx, ack = map(int, line.split()[2:])
            if launch:
                if accepted:
                    sent.append((t, d))
                if tx != new_tx:
                    changes.append(t)
            else:
                if take:
                    takes.append((last_b, t, new_rx, ack))
                    self.assertEqual(new_rx, tx)
                last_b = t
            if launch or not take:
                self.assertEqual(rx, new_rx)
            tx, rx = new_tx, new_rx
        self.assertEqual(sent, [(0, int(row["sent"]))])
        self.assertEqual(changes, [int(row["tx_change_ps"])])
        self.assertEqual(takes, [tuple(int(row[k]) for k in ("previous_b_ps", "take_ps", "received", "ack"))])
        previous, capture, received, _ = takes[0]
        self.assertEqual(rx, received)
        late = any(previous < t <= capture for t in changes)
        self.assertEqual("violated" if late else "held", row["data_hold"])
        self.assertEqual("correct" if received == sent[0][1] else "stale", row["delivery"])
