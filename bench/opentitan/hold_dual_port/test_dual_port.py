"""Both directions need independent checks of request and write enable."""
import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import dual_port
else:
    import dual_port


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"] if v["name"] in {
                "reg_we", "a_write", "a_req", "b_req", "b_write", "a_addr", "b_addr", "a_en", "b_en", "b_hold", "q"}}


class DualPort(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and dual_port.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_idle_and_prior_traffic(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            dual_port.run(out)
            self.assertEqual((out / "results.csv").read_bytes(), (dual_port.HERE / "cases.csv").read_bytes())
            with (out / "results.csv").open() as f:
                self.assertEqual(len(list(csv.DictReader(f))), 4)
            for ip in ("usbdev", "spi_device"):
                for write in (0, 1):
                    w = witness(out / ip / f"a_{write}.json")
                    self.assertEqual((w["q"], w["reg_we"], w["a_req"], w["a_write"]), (0, 0, 1, write))
                    self.assertEqual((w["b_req"], w["b_write"], w["b_en"], w["b_hold"]), (0, 0, 0, 1))
                for name, write in (("read_b", 0), ("write_b", 1)):
                    w = witness(out / ip / f"{name}.json")
                    self.assertEqual((w["reg_we"], w["a_req"], w["b_req"]), (0, 1, 1))
                    self.assertEqual((w["b_write"], w["a_write"]), (write, 1 - write))
                    self.assertEqual(w["a_addr"], w["b_addr"])
                    self.assertNotEqual(w["q"], 0)
                    self.assertEqual((bool(w["a_en"]), bool(w["b_en"]), w["b_hold"]), (not write, write, write))


if __name__ == "__main__":
    unittest.main()
