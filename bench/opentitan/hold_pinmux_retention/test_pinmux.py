"""Check the top-level low-power alias and a warm sleep re-entry."""

import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import pinmux
else:
    import pinmux


@unittest.skipUnless(
    pinmux.FILELIST.is_file() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
)
class PinmuxTest(unittest.TestCase):
    def test_retention(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            pinmux.run(out)
            self.assertEqual(
                (out / "observed.csv").read_text(), (pinmux.HERE / "expected.csv").read_text()
            )
            log = (out / "prove.log").read_text()
            self.assertEqual(log.count("no model found: SUCCESS!"), 2)
            self.assertEqual(log.count("model found: FAIL!"), 1)
            signals = json.loads((out / "reentry.json").read_bytes())["signal"]
            w = {s["name"]: int(s["data"][0], 2) if "data" in s else int(s["wave"][0]) for s in signals}
            self.assertEqual(
                (w["rst_n"], w["previous_sleep"], w["low_power"], w["sleep_d"]), (1, 1, 0, 0)
            )
            self.assertEqual((w["prior"], w["awake"], w["again"]), ((1 << 142) - 1, (1 << 142) - 1, 0))


if __name__ == "__main__":
    unittest.main()
