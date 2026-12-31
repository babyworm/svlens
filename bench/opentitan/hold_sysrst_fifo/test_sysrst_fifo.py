"""Exercise actual FIFO feedback and a one-operand repair control."""

import csv
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import sysrst_fifo as fifo
else:
    import sysrst_fifo as fifo


class SysrstTest(unittest.TestCase):
    def test_inventory(self):
        with (fifo.HERE / "expected.csv").open() as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual(len(rows), 33)
        self.assertEqual(len({(r["source"], r["dest"]) for r in rows}), 33)
        self.assertEqual(len({r["source"] for r in rows}), 11)
        self.assertEqual(len({r["strobe"] for r in rows}), 7)
        self.assertEqual(sum(int(r["width"]) for r in rows), 284)

    @unittest.skipUnless(
        fifo.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
    )
    def test_pinned_rtl(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            fifo.generate(out)
            self.assertEqual(
                (out / "observed.csv").read_text(), (fifo.HERE / "expected.csv").read_text()
            )
            for name in ("original", "mutant", "two"):
                self.assertGreater((out / f"{name}.vcd").stat().st_size, 0)
            for name in ("original", "mutant"):
                for line in (out / f"{name}.f").read_text().splitlines():
                    # A relative path from /tmp can contain the whole checkout path.
                    if line and not line.startswith("+define+"):
                        path = Path(line.removeprefix("+incdir+"))
                        self.assertFalse(path.is_absolute(), line)
                        self.assertTrue((out / path).exists(), line)
            self.assertEqual((out / "proof.log").read_text().count("no model found: SUCCESS!"), 2)
            self.assertEqual((out / "proof.log").read_text().count("model found: FAIL!"), 2)


if __name__ == "__main__":
    unittest.main()
