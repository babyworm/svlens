"""Exercise the bounded checker and distinguish missing evidence from a proof."""

import csv
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import startup
else:
    import startup


class StartupTests(unittest.TestCase):
    def test_omitted_checks_are_not_passes(self):
        row = {
            "source": "usb_startup.link_state_q",
            "dest": "usb_startup.stage1",
            "rule": "Ac_cdc04",
            "sync_type": "two_ff",
        }
        with self.assertRaises(ValueError):
            startup.classify([], True)
        self.assertEqual(startup.classify([row], True), ("not_checked", "not_checked", 0))
        row["hold_check"] = {"status": "unproven"}
        self.assertEqual(startup.classify([row], True), ("unproven", "not_checked", 0))
        row["hold_check"] = {
            "status": "violated",
            "trace": ["change", "sample"],
            "periodic": {"status": "unsupported"},
        }
        self.assertEqual(startup.classify([row], True), ("violated", "unsupported", 2))
        self.assertEqual(startup.classify([row], False), ("violated", "not_requested", 2))

    @unittest.skipUnless(shutil.which("yosys"), "requires Yosys")
    def test_schedules_and_witnesses(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            startup.run(out)
            with (startup.HERE / "expected.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 4)
            for row in rows:
                trace = startup.read_vcd(out / row["vcd"])
                n = int(row["capture_step"])
                for step, signal in (
                    (1, "usb_reset_n"),
                    (2, "vbus"),
                    (3, "usb_tick"),
                    (n, "changed_capture"),
                    (n, "late_capture"),
                    (n + 1, "stage1"),
                    (n + 1, "stage2"),
                ):
                    with self.subTest(case=row["vcd"], step=step, signal=signal):
                        wrong = [sample.copy() for sample in trace]
                        wrong[step - 1][signal] ^= 1
                        with self.assertRaises(ValueError):
                            startup.verify_trace(row, wrong)
                with self.assertRaises(ValueError):
                    startup.verify_trace(row, trace[:-1])


if __name__ == "__main__":
    unittest.main()
