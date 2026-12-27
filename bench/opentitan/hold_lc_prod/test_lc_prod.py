"""Both enabled modes must refute the disabled-debug claim after reset release."""

import csv
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import lc_prod
else:
    import lc_prod


@unittest.skipUnless(
    lc_prod.FILELIST.is_file() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
)
class LifecycleTest(unittest.TestCase):
    def test_orig_rtl_and_debug_enabled_controls(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            lc_prod.run(out)
            self.assertEqual(
                (out / "observed.csv").read_text(),
                (lc_prod.ROOT / "expected.csv").read_text(),
            )
            with (out / "observed.csv").open() as stream:
                actual = {row["state"]: row["debug"] for row in csv.DictReader(stream)}
            self.assertEqual(
                actual,
                {"LcStProdEnd": "Off", "LcStProd": "Off", "LcStDev": "On", "LcStRma": "On"},
            )
            log = (out / "lc.log").read_text()
            self.assertEqual(log.count("SAT proof finished - no model found: SUCCESS!"), 7)
            self.assertEqual(log.count("SAT proof finished - model found: FAIL!"), 2)
            for state, debug in actual.items():
                trace = (out / f"{state}.vcd").read_text()
                values = lc_prod.samples(trace, "lc_hw_debug_en_o")
                self.assertEqual(values[0], "0101")
                self.assertEqual(values[-1], "1010" if debug == "On" else "0101")


if __name__ == "__main__":
    unittest.main()
