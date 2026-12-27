"""Independent CSR idle proof and adversarial write/reset controls."""
import json
import shutil
import tempfile
import unittest
from collections import Counter
from pathlib import Path

if __package__:
    from . import idle
else:
    import idle


def witness(path):
    return {v["name"]: (int(v["data"][0], 2) if "data" in v else int(v["wave"][0]))
            for v in json.loads(path.read_bytes())["signal"]}


class CsrIdleTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and idle.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_idle_vs_write_reset_and_hardware(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            rows = idle.generate(out)
            expected = {"spi_device": (411, 793, 8, 38), "usbdev": (111, 235, 67, 75)}
            self.assertEqual(len({r["source"] for r in rows}), 597)
            for ip, (sw, sw_bits, hw, hw_bits) in expected.items():
                fields = [r for r in rows if r["ip"] == ip]
                self.assertEqual(Counter(r["idle"] for r in fields), {"held": sw, "open": hw})
                self.assertEqual(sum(r["width"] for r in fields if r["idle"] == "held"), sw_bits)
                self.assertEqual(sum(r["width"] for r in fields if r["idle"] == "open"), hw_bits)
                proof = out / ip
                reset = witness(proof / "reset.json")
                self.assertEqual(reset["rst_ni"], 0)
                self.assertEqual((reset["q"] ^ reset["updated"]) & ((1 << sw_bits) - 1), (1 << sw_bits) - 1)
                self.assertEqual(witness(proof / "hardware.json")["hw_change"], 1)
                for word in range(8 if ip == "spi_device" else 1):
                    data = witness(proof / f"write_{word}.json")
                    self.assertEqual(data["reg_we"], 1)
                    self.assertEqual(data["reg_addr"], 0x34 + 4 * word if ip == "spi_device" else 0x5c)
            self.assertEqual(sum(".u_cmd_filter_" in r["source"] and r["idle"] == "held" for r in rows), 256)
            self.assertEqual(sum(".u_iso_iso_" in r["source"] and r["idle"] == "held" for r in rows), 12)
            rxerr, = (r for r in rows if ".u_intr_state_rxerr.q" in r["source"])
            self.assertEqual((rxerr["idle"], rxerr["integrated"]), ("open", "held"))
            test = witness(out / "rxerr/test.json")
            self.assertEqual((test["reg_we"], test["reg_addr"], test["reg_wdata"] & 8), (1, 8, 8))
            self.assertEqual((test["q"], test["d"], test["de"], test["test_we"]), (0, 1, 1, 1))
            for bank in ("rxf", "rxlvl", "txlvl", "rxoverflow", "txunderflow", "device_address"):
                event = witness(out / bank / "event.json")
                self.assertEqual((event["reg_we"], event["de"]), (0, 1))
                self.assertNotEqual(event["q"], event["d"])
            self.assertEqual(Counter(r["integrated"] for r in rows), {"held": 523, "open": 6, "unchecked": 68})


if __name__ == "__main__":
    unittest.main()
