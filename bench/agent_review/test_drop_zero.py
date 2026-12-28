"""A safe transfer can still stall. Run with Verilator 5 and svlens on PATH.

    SVLENS_BINARY=build-release/svlens python3 -B bench/agent_review/test_drop_zero.py -v
"""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

if __package__:
    from . import score
else:
    import score


SVLENS = os.environ.get("SVLENS_BINARY") or shutil.which("svlens") or ""


def birch(drop_zero):
    rtl = (score.HERE / "rtl/birch.sv").read_text()
    rtl = rtl.replace("if (offer) payload", "if (accept) payload")
    if drop_zero:
        # The low bit cannot change while the sender awaits an acknowledgement.
        rtl = rtl.replace("take = allow &&", "take = allow && payload[0] &&")
    return rtl


class DropZeroTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("verilator"), "requires Verilator with --timing")
    def test_pending_word_at_drain(self):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "rtl")
            shutil.copytree(score.HERE / "rtl", rtl)
            for drop in (False, True):
                (rtl / "birch.sv").write_text(birch(drop))
                runs = score.simulate(rtl, "messages", Path(tmp, f"build-{drop}"))
                for schedule, run in zip(score.SCHEDULES, runs, strict=True):
                    with self.subTest(drop=drop, schedule=schedule):
                        row = run["birch"]
                        self.assertGreater(row["accepted"], 0)
                        self.assertEqual(row["accepted"] - row["consumed"], int(drop))
                        self.assertEqual(row["errors"] > 0, drop)

    @unittest.skipUnless(SVLENS, "set SVLENS_BINARY or put svlens on PATH")
    def test_safety_proofs_do_not_require_progress(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            design = root / "birch.sv"
            for drop in (False, True):
                with self.subTest(drop=drop):
                    design.write_text(birch(drop))
                    out = root / f"out-{drop}"
                    result = subprocess.run([SVLENS, "cdc", "--top", "birch", "--format", "json",
                                             "--data-delivery", score.HERE / "delivery.yaml",
                                             "-q", "-o", out, design], capture_output=True, text=True, timeout=30)
                    self.assertIn(result.returncode, range(255), result.stderr)
                    rows = json.loads((out / "cdc_report.json").read_text())["crossings"]
                    data, = [r["hold_check"] for r in rows if r["source"] == "birch.payload"
                             and r["dest"] == "birch.result" and "hold_check" in r]
                    delivery, = [r["delivery_check"] for r in rows if "delivery_check" in r]
                    self.assertEqual(data["status"], "proven")
                    self.assertEqual(delivery["status"], "proven")


if __name__ == "__main__":
    unittest.main()
