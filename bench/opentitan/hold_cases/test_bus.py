"""Counterexamples must cross the real TL-UL adapter and update the intended FFs."""

import csv
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from bus import FILELIST, HERE, check


@unittest.skipUnless(
    FILELIST.is_file() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
)
class RegisterBusTest(unittest.TestCase):
    def test_late_and_early_writes(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            check(out)
            with (out / "bus.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len({(r["source"], r["dest"]) for r in rows}), 12)
            self.assertEqual(
                {(r["early"], r["late"]) for r in rows}, {("held", "changed")}
            )
            # Use a read-only register on the late write. The acceptance and
            # non-vacuity checks must reject the old labels on a failed rerun.
            src = (HERE / "bus.sv").read_text()
            altered = src.replace(
                "PWRMGR_WAKEUP_EN_OFFSET", "PWRMGR_CTRL_CFG_REGWEN_OFFSET"
            )
            self.assertNotEqual(src, altered)
            with self.assertRaises(subprocess.CalledProcessError):
                check(out, design=altered)
            self.assertFalse((out / "bus.csv").exists())
            self.assertIn(
                "SAT proof finished - model found", (out / "bus.log").read_text()
            )


if __name__ == "__main__":
    unittest.main()
