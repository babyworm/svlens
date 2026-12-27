"""Check the CSB reset fanout and its negative controls against Earlgrey."""
import csv
import json
import shutil
import tempfile
import unittest
from collections import Counter
from pathlib import Path

if __package__:
    from . import spi_reset
else:
    import spi_reset


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class SpiReset(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and spi_reset.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_reset_pins_and_live_fifos(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            spi_reset.run(out)
            expected = list(csv.DictReader((spi_reset.HERE / "cases.csv").read_text().splitlines()))
            actual = list(csv.DictReader((out / "results.csv").read_text().splitlines()))
            self.assertEqual(len({(r["source"], r["dest"]) for r in actual}), 79)
            self.assertEqual([(r["source"], r["dest"], r["result"]) for r in actual],
                             [(r["source"], r["dest"], r["expected"]) for r in expected])
            self.assertEqual(Counter(r["result"] for r in actual), {"source": 17, "dest": 5, "both": 25, "neither": 32})
            banks = list(csv.DictReader((out / "banks.csv").read_text().splitlines()))
            forced = [r for r in banks if r["reset"] == "rst_spi_n"]
            self.assertEqual((len(forced), sum(int(r["width"]) for r in forced)), (23, 146))
            self.assertTrue(all(len(r["value"]) == int(r["width"]) for r in forced))
            active = witness(out / "live.json")
            self.assertEqual((active["scan"], active["csb"], active["forced"], active["spi_mode"]), (5, 1, 0, 0))
            self.assertEqual((active["rst_rxfifo_n"], active["rst_txfifo_n"], active["sram_rst_n"]), (1, 1, 1))
            for file, scan, csb in (("selected", 5, 0), ("scan", 10, 1)):
                control = witness(out / f"{file}.json")
                self.assertEqual((control["scan"], control["csb"], control["forced"]), (scan, csb, (1 << 146) - 1))


if __name__ == "__main__":
    unittest.main()
