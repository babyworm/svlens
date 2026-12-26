"""Check flash_ctrl read/erase/prog-error/lcmgr one-edge guards and open controls."""

import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

from ctrl_guard import GATE_BLOCKED, LCMGR_BLOCKED, prove
from flash import FILELIST


@unittest.skipUnless(
    FILELIST.exists() and shutil.which("yosys"), "requires OpenTitan and Yosys/Slang"
)
class CtrlGuardTest(unittest.TestCase):
    def test_flash_ctrl_guards_and_open_controls(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            rows = prove(out)
            self.assertEqual(len(rows), len(GATE_BLOCKED) + len(LCMGR_BLOCKED))
            with (out / "labels.csv").open() as stream:
                csv_rows = list(csv.DictReader(stream))
            self.assertEqual(len(csv_rows), 17)
            self.assertTrue(all(r["proof"] == "blocked" for r in csv_rows))
            for wname in ("open_prog_done.json", "open_ctrl_rsp.json"):
                self.assertTrue((out / wname).is_file())
                self.assertTrue(json.loads((out / wname).read_bytes())["signal"])


if __name__ == "__main__":
    unittest.main()
