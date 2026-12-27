"""Distinguish the start window from the settled clock hints."""
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import hints
else:
    import hints


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class ClockHints(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and hints.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_startup_and_settled(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            hints.run(out)
            self.assertEqual((out / "results.csv").read_bytes(), (hints.HERE / "cases.csv").read_bytes())
            for ticks in (0, 1):
                s = witness(out / f"early_{ticks}.json")
                self.assertEqual((s["reg_we"], s["hint_q"], s["idle"]), (0, 15, 15))
                self.assertEqual((s["first_q"], s["second_q"]), (15 * ticks, 0))
                self.assertEqual((s["first_d"], s["second_d"]), (15, 15 * ticks))
                self.assertEqual((s["status_q"], s["status_d"]), (15, 0))
            late = witness(out / "late.json")
            self.assertEqual((late["idle"], late["second_q"], late["status_q"], late["status_d"]), (15, 15, 0, 15))
            write = witness(out / "write.json")
            self.assertEqual((write["reg_addr"], write["reg_wdata"] & 15), (0x10, 0))
            self.assertEqual((write["reg_we"], write["hint_q"], write["hint_d"]), (1, 15, 0))


if __name__ == "__main__":
    unittest.main()
