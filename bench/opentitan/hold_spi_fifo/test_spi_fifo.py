"""Replay the reset invariant and independently relax each external condition."""

import csv
import json
import re
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import spi_fifo
else:
    import spi_fifo


def witness(path):
    return {
        s["name"]: int(s["data"][0], 2) if "data" in s else int(s["wave"][0])
        for s in json.loads(path.read_bytes())["signal"]
    }


class FifoTest(unittest.TestCase):
    @unittest.skipUnless(
        spi_fifo.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
    )
    def test_top(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            spi_fifo.run(out)
            self.assertEqual(
                (out / "banks.csv").read_text(), (spi_fifo.HERE / "expected.csv").read_text()
            )
            with (out / "banks.csv").open() as stream:
                rows = list(csv.DictReader(stream))
            widths = {r["bank"]: int(r["width"]) for r in rows}
            for reg in ("u_rxf_ctrl.wptr", "u_txf_ctrl.rptr"):
                self.assertEqual(widths["top_earlgrey.u_spi_device.u_fwmode." + reg], 13)
            self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 2)
            warm = witness(out / "warm.json")
            self.assertEqual((warm["csb"], warm["scan"], warm["rst"], warm["reg_we"]), (1, 5, 1, 0))
            self.assertNotEqual(warm["rx"], warm["rx_next"])
            self.assertNotEqual(warm["tx"], warm["tx_next"])
            self.assertEqual(witness(out / "write.json")["csr_next"], 4)
            self.assertEqual(witness(out / "selected.json")["cnt_next"], 6)
            self.assertEqual(witness(out / "scan.json")["all_reset"], 0)
            for name, steps in (("rx", 40), ("tx", 12)):
                trace = (out / f"{name}.vcd").read_text()
                signal = re.search(r"\$var wire 13 (\S+) \\" + name + " ", trace)
                if signal is None:
                    self.fail(f"Missing {name} pointer in VCD")
                samples = re.findall(rf"^b([01]+) {re.escape(signal[1])}$", trace, re.MULTILINE)
                self.assertEqual(len(samples), steps)
                self.assertEqual([int(v, 2) for v in samples[1:]], [0] * (steps - 2) + [4])
            self.assertEqual((out / "history.log").read_text().count("model found: FAIL!"), 2)


if __name__ == "__main__":
    unittest.main()
