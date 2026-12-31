"""Require the induction base, closure and both assumption controls."""
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import edn_idle
else:
    import edn_idle


class EdnIdle(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and edn_idle.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_ack(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            edn_idle.run(out)
            self.assertEqual((out / "results.csv").read_bytes(), (edn_idle.HERE / "expected.csv").read_bytes())
            ports = json.loads((out / "dut.json").read_bytes())["modules"]["dut"]["ports"]
            self.assertEqual(len(ports["q"]["bits"]), 14)
            self.assertEqual(len(ports["d"]["bits"]), 14)
            for name in ("no_otp_reset", "allow_write"):
                signals = json.loads((out / (name + ".json")).read_bytes())["signal"]
                self.assertEqual({s["name"] for s in signals}, {"reg_we", "edn_ack_i", "enable_d"})


if __name__ == "__main__":
    unittest.main()
