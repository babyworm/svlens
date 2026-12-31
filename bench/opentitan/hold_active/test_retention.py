"""Require both a blocked active cycle and a working sleep entry."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import retention
else:
    import retention


@unittest.skipUnless(
    retention.FILELIST.is_file() and shutil.which("yosys"), "requires Earlgrey and Yosys"
)
class RetentionTest(unittest.TestCase):
    def test_pinmux_and_guard_mutations(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            rtl = retention.extract(retention.FILELIST)
            retention.run_sat(out, rtl)
            self.assertTrue((out / "entry.json").is_file())
            for broken in ("1'b0", "1'b1"):
                # A tied-off trigger masks entry. A stuck trigger allows active writes.
                mutant = rtl.replace("sleep_en_i & ~sleep_en_q", broken)
                self.assertNotEqual(rtl, mutant)
                with self.assertRaises(subprocess.CalledProcessError):
                    retention.run_sat(out, mutant)
                self.assertFalse((out / "entry.json").exists())


if __name__ == "__main__":
    unittest.main()
