"""Separate a reset request, a capture and a post-edge slot value."""

import csv
import os
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import terminal
else:
    import terminal


class TestTerminal(unittest.TestCase):
    def test_labels_separate_an_armed_capture_and_a_terminal_event(self):
        with (terminal.HERE / "expected.csv").open() as f:
            rows = {r["query"]: r for r in csv.DictReader(f)}
        self.assertEqual(len(rows), 14)
        self.assertEqual({q for q, r in rows.items() if r["result"] == "unsat"},
                         {"reset_base", "induction", "request", "source", "leaf"})
        self.assertEqual(rows["terminal"]["result"], "pdr_pass")
        for q in ("ndm", "late", "stall", "locked"):
            self.assertEqual((rows[q]["dump"], rows[q]["cpu_up_after"]), ("1", "0"))
        self.assertEqual(rows["locked"]["capture"], "0")
        self.assertEqual(rows["ndm"]["capture"], "1")
        self.assertEqual(rows["late"]["slot2_after"], "256")
        self.assertEqual(rows["stall"]["slot2_after"], "252")
        self.assertEqual(rows["stale"]["slot2_after"], "")

    def test_event_and_storage_refer_to_different_samples(self):
        wave = {
            "low_power": [0, 1], "cpu_up": [1, 0], "sys_src": [1, 0], "dump_capture": [1, 0],
            "capture": [1, 0], "armed": [1, 0], "incoming": [256, 0], "stored": [0, 256],
        }
        self.assertEqual(terminal.sample(wave, 1), (1, 0, 1, 1, 0, 0, 256))
        for key, samples in (("armed", [0, 0]), ("stored", [0, 0]), ("cpu_up", [0, 1]),
                             ("sys_src", [0, 1]), ("capture", [1])):
            with self.subTest(key=key), self.assertRaises(ValueError):
                terminal.sample({**wave, key: samples}, 1)

    @unittest.skipUnless(os.environ.get("CPU_TERMINAL_RTL"), "needs pinned RTL, Yosys with Slang and ABC")
    def test_power_and_slot_mutations_invalidate_the_proof(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            receiver, _ = terminal.prepare(out)
            path = out / "receiver.sv"
            rtl = path.read_text()
            for original, changed in (("dump_capture && !low_power", "dump_capture"),
                                      ("sampled <= incoming", "sampled <= ~incoming")):
                with self.subTest(changed=changed):
                    self.assertEqual(rtl.count(original), 1)
                    path.write_text(rtl.replace(original, changed))
                    terminal.yosys(out, "mutation", receiver + terminal.check.AIG)
                    log = terminal.check.command(out, "pdr", ["yosys-abc", "-c", "read_aiger cpu.aig; pdr"])
                    self.assertIn("asserted in frame", log)

    @unittest.skipUnless(os.environ.get("CPU_TERMINAL_RTL"), "needs pinned RTL, Yosys with Slang and ABC")
    def test_verified_results_and_fresh_witnesses(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            terminal.run(out)
            self.assertEqual((out / "results.csv").read_text(), (terminal.HERE / "expected.csv").read_text())
            for query in ("late", "ndm", "scan", "stale"):
                self.assertTrue((out / f"{query}.vcd").stat().st_size)
            self.assertFalse((out / "induction.vcd").exists())


if __name__ == "__main__":
    unittest.main()
