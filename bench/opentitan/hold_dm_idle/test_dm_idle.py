"""Replay the no-write induction and the two earlier-DMI histories."""

import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import dm_idle
else:
    import dm_idle


samples = dm_idle.samples


class DMTest(unittest.TestCase):
    def test_shared_reset_history_rejects_a_split_flash_reset(self):
        nets = {"u_dm_top.i_dm_csrs.rst_ni": {"bits": [2]}, "u_flash_ctrl.rst_ni": {"bits": [2]},
                "u_flash_eflash.rst_ni": {"bits": [3]}}
        with self.assertRaisesRegex(ValueError, "shared reset"):
            dm_idle.extract({"cells": {}, "netnames": nets})

    def test_reader_settling_requires_complete_transition_graph(self):
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            dm_idle.settle_reader({"0" * 20})
        with self.assertRaisesRegex(ValueError, "Ambiguous"):
            dm_idle.settle_reader({"0" * 20, "0" * 19 + "1"})

        with self.assertRaisesRegex(ValueError, "reset state"):
            dm_idle.settle_reader({f"{i:010b}{1:010b}" for i in range(1024)})

    @unittest.skipUnless(dm_idle.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Slang")
    def test_top(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            dm_idle.run(out)
            self.assertEqual(
                (out / "banks.csv").read_text(), (dm_idle.HERE / "expected.csv").read_text()
            )
            self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 2)
            self.assertEqual(
                (out / "request.csv").read_bytes(), (dm_idle.HERE / "request.csv").read_bytes()
            )
            self.assertEqual((out / "request.log").read_text().count("no model found: SUCCESS!"), 1)
            self.assertEqual(samples(out / "stale_read.vcd", "valid"), [1])
            self.assertEqual(samples(out / "stale_write.vcd", "valid"), [0, 0, 1])
            self.assertEqual((out / "settling.csv").read_bytes(), (dm_idle.HERE / "settling.csv").read_bytes())
            self.assertEqual((out / "settling.log").read_text().count("no model found: SUCCESS!"), 3)
            for kind, valid, state in (
                ("drain", [0] + [1] * 8 + [0], [8, 64, 1, 2, 3, 4, 5, 6, 7, 0]),
                ("stall", [0, 1, 0], [8, 64, 0]),
            ):
                trace = out / f"{kind}.vcd"
                self.assertEqual(samples(trace, "read_state")[-len(state):], state)
                self.assertEqual(samples(trace, "valid"), valid)
                self.assertEqual(samples(trace, "ready"), [int(kind == "drain")] * len(state))
            self.assertEqual((out / "latency.csv").read_bytes(), (dm_idle.HERE / "latency.csv").read_bytes())
            self.assertIn("Induction step proven: SUCCESS!", (out / "latency.log").read_text())
            for name, valid, read_count in (
                ("new", "00100", 1), ("old", "00010", 1), ("pause", "0000001110", 1),
                ("wait", "0001110", 1), ("no_launch", "00000", 0), ("no_reader", "00000", 0),
            ):
                trace = out / f"{name}.vcd"
                self.assertEqual(samples(trace, "valid"), list(map(int, valid)))
                self.assertEqual(sum(samples(trace, "consume")), read_count)
                self.assertEqual(sum(samples(trace, "launch")), int(name != "no_launch"))
            self.assertEqual((out / "epochs.csv").read_bytes(), (dm_idle.HERE / "epochs.csv").read_bytes())
            self.assertEqual((out / "epochs.log").read_text().count("no model found: SUCCESS!"), 6)
            for name, valid, launches, reads in (
                ("stale", "00000100", 1, 0), ("guarded", "00000000", 1, 0),
                ("accepted", "00000111", 1, 1),
                ("overlap", "00000000", 1, 0), ("ordered", "00000000", 1, 0),
                ("fresh", "00000010", 2, 1), ("writer_only", "00010001", 1, 1),
                ("reader_only", "00010001", 1, 1),
            ):
                with self.subTest(name=name):
                    trace = out / f"{name}.vcd"
                    self.assertEqual(samples(trace, "valid"), list(map(int, valid)))
                    self.assertEqual(sum(samples(trace, "launch")), launches)
                    self.assertEqual(sum(samples(trace, "consume")), reads)
            self.assertEqual((out / "lane.log").read_text().count("no model found: SUCCESS!"), 5)
            self.assertEqual((out / "lane.csv").read_bytes(), (dm_idle.HERE / "lane.csv").read_bytes())
            for kind, prior, payload, after in (
                ("clear", 1, 0, 0), ("activate", 0, 3, 1), ("set", 1, 3, 3)
            ):
                with self.subTest(kind=kind):
                    trace = out / f"{kind}.vcd"
                    # A stale reserved bit can change the word without activating DM.
                    request = (0x10 << 34) | (2 << 32) | payload
                    self.assertEqual(samples(trace, "control"), [prior])
                    self.assertEqual(samples(trace, "request"), [request])
                    self.assertEqual(samples(trace, "next_control"), [after])
                    signals = ("sampled", "active", "accepted_write", "data_bit", "sampled_d", "changed")
                    self.assertEqual([samples(trace, signal)[-1] for signal in signals],
                                     [0, prior & 1, 1, payload >> 1, after >> 1, 1])
            self.assertEqual((out / "capture.csv").read_bytes(), (dm_idle.HERE / "capture.csv").read_bytes())
            self.assertEqual((out / "capture.log").read_text().count("no model found: SUCCESS!"), 13)
            for kind, tick, sample, first, second in (
                ("pulse", "001111110", "000000000", "000000100", "000000010"),
                ("miss", "001110110", "000000000", "000000000", "000000000"),
                ("early", "001110110", "000010000", "000001100", "000000010"),
                ("lost", "001111110", "000001000", "000000000", "000000000"),
                ("double", "001111110", "000010000", "000001100", "000000110"),
                ("advanced", "001111110", "000011000", "000001000", "000000100"),
            ):
                with self.subTest(kind=kind):
                    trace = out / f"{kind}.vcd"
                    self.assertEqual(samples(trace, "control")[1:], [0, 0, 1, 1, 2, 0, 0, 0])
                    self.assertEqual(samples(trace, "ready")[2:5:2], [1, 1])
                    self.assertEqual(samples(trace, "take_new"), list(map(int, sample)))
                    self.assertEqual(samples(trace, "tick"), list(map(int, tick)))
                    self.assertEqual(samples(trace, "first")[1:], list(map(int, first[1:])))
                    self.assertEqual(samples(trace, "observed")[1:], list(map(int, second[1:])))
            for data, result in ((3, 3), (2, 0)):
                trace = out / f"write{data}.vcd"
                self.assertEqual(samples(trace, "control")[-5:], [0, 1, 1, data, result])
                self.assertEqual(samples(trace, "sampled")[-2:], [1, result >> 1])
                self.assertEqual(samples(trace, "valid")[-5:], [1, 0, 1, 0, 0])
                self.assertEqual(samples(trace, "ready")[-5::2][:2], [1, 1])


if __name__ == "__main__":
    unittest.main()
