"""Check the no-write timer counterexample against the pinned peripheral RTL."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
OT = HERE.parent / ".ot-src"


@unittest.skipUnless(shutil.which("yosys") and OT.is_dir(), "requires OpenTitan and Yosys/Slang")
class TimerTest(unittest.TestCase):
    def test_enabled_and_masked(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            subprocess.run(["bash", HERE / "run.sh", out], check=True)
            log = (out / "timer.log").read_text()
            self.assertEqual(log.count("SAT proof finished - no model found: SUCCESS!"), 2)
            self.assertEqual(log.count("SAT proof finished - model found: FAIL!"), 1)
            self.assertIn("irq", (out / "timer.vcd").read_text())
            steps = [s.split() for s in log.splitlines()]
            for name, expected in (("expired", "0111"), ("pending", "0011"), ("irq", "0001")):
                values = [s[2] for s in steps if len(s) >= 3 and s[1] == "\\" + name]
                self.assertEqual("".join(values), expected, name)


if __name__ == "__main__":
    unittest.main()
