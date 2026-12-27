"""Replay independently extracted receiver guards on the pinned Earlgrey RTL."""

import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import crash_idle
else:
    import crash_idle


def sample(path):
    return {
        s["name"]: int(s["data"][0], 2) if "data" in s else int(s["wave"][0])
        for s in json.loads(path.read_bytes())["signal"]
    }


class ReceiverTest(unittest.TestCase):
    @unittest.skipUnless(
        crash_idle.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
    )
    def test_top(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            crash_idle.run(out)
            self.assertEqual(
                (out / "banks.csv").read_text(), (crash_idle.HERE / "expected.csv").read_text()
            )
            self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 3)
            self.assertEqual(sample(out / "enable.json")["en_d"], 1)
            self.assertEqual(sample(out / "capture.json")["slots_d"], (1 << 128) - 1)
            self.assertEqual(sample(out / "hint_write.json")["hint_d"], 1)
            for cpu in (0, 1):
                values = sample(out / f"cpu{cpu}.json")
                self.assertEqual(values["sleeping"], cpu)
                self.assertEqual((values["hint"], values["fsm"], values["record"]), (1, 10, 1))
                self.assertEqual((values["fall"], values["entry"]), (1 - cpu, cpu))
                self.assertEqual(values["info_d"], (1 - cpu) << 5)
            self.assertEqual(sample(out / "reentry.json")["record_d"], 1)


if __name__ == "__main__":
    unittest.main()
