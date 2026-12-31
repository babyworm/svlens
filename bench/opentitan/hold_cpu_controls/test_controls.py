"""Check independent labels and reject incomplete or stale proof evidence."""

import csv
import json
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.hold_cpu_controls import check


class ControlTest(unittest.TestCase):
    def test_cases_include_positive_controls(self):
        with (check.HERE / "expected.csv").open() as stream:
            rows = list(csv.DictReader(stream))
        labels = {row["query"]: row["result"] for row in rows}
        self.assertEqual(len(labels), len(rows))
        self.assertEqual(labels["receiver_capture"], "unsat")
        for name in ("active_armed", "ndm_capture", "request_capture", "hint_capture"):
            self.assertEqual(labels[name], "sat")

    def test_missing_or_wrong_witness(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            success = "SAT proof finished - no model found: SUCCESS!\n"
            failure = "SAT proof finished - model found: FAIL!\n"
            with self.assertRaises(ValueError):
                check.read_results(out, ["a", "b"], success)
            with self.assertRaises(ValueError):
                check.read_results(out, ["a"], failure)
            (out / "a.vcd").write_text("example")
            self.assertEqual(
                check.read_results(out, ["a", "b"], failure + success),
                [("a", "sat"), ("b", "unsat")],
            )
            with self.assertRaises(ValueError):
                check.read_results(out, ["a"], success)

    def test_incomplete_proof_cannot_label_paths(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            with self.assertRaises(ValueError):
                check.publish(out, [("receiver_capture", "unsat")])
            self.assertFalse((out / "captures.csv").exists())

    def test_only_requested_control_changes(self):
        for name in check.CAUSES:
            schedule = check.schedule(name)
            self.assertEqual(list(schedule["reg_we"]), [14])
            changed = [
                pin for pin in ("hint", "reset_reqs_i", "ndm_i") if schedule[pin]
            ]
            self.assertEqual(len(changed), int(name != "active_armed"))

    @unittest.skipUnless(
        os.getenv("HOLD_CPU_NET") and shutil.which("yosys"),
        "requires HOLD_CPU_NET and Yosys with Slang",
    )
    def test_real_cuts(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            (out / "receiver_capture.vcd").write_text("stale")
            check.run(out, Path(os.environ["HOLD_CPU_NET"]))
            self.assertEqual(
                (out / "results.csv").read_bytes(),
                (check.HERE / "expected.csv").read_bytes(),
            )
            self.assertFalse((out / "receiver_capture.vcd").exists())
            with (out / "captures.csv").open() as stream:
                rows = list(csv.DictReader(stream))
            self.assertEqual(len(rows), 4)
            self.assertEqual(len({r["source"] for r in rows}), 4)
            self.assertEqual(len({r["dest"] for r in rows}), 1)
            self.assertEqual({r["capture"] for r in rows}, {"excluded"})
            self.assertEqual({r["data_hold"] for r in rows}, {"not_exercised"})
            with (out / "registers.csv").open() as stream:
                registers = list(csv.DictReader(stream))
            self.assertEqual(sum(int(r["width"]) for r in registers), 454)
            self.assertEqual({r["profile"] for r in rows}, {"cold_rv_tap"})
            for name in (
                "request_capture",
                "ndm_capture",
                "hint_capture",
                "active_armed",
            ):
                self.assertTrue((out / f"{name}.vcd").stat().st_size > 0)
            wave = json.loads((out / "request_capture.json").read_text())
            pulse = next(s for s in wave["signal"] if s["name"] == "hint")
            pulse["wave"] = "41" + "." * (check.STEPS - 1)
            bad = out / "mutated.json"
            bad.write_text(json.dumps(wave))
            with self.assertRaisesRegex(ValueError, "Unexpected hint history"):
                check.check_trace(bad, "request_capture")


if __name__ == "__main__":
    unittest.main()
