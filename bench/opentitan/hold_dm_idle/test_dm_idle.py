"""Replay the no-write induction and the two earlier-DMI histories."""

import re
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import dm_idle
else:
    import dm_idle


def samples(path, name):
    trace = path.read_text()
    key = re.search(r"\$var wire \d+ (\S+) \\" + name + " ", trace)[1]
    return [
        int(v or single, 2)
        for v, single in re.findall(rf"^(?:b([01]+) |([01])){re.escape(key)}$", trace, re.MULTILINE)
    ]


class DMTest(unittest.TestCase):
    @unittest.skipUnless(dm_idle.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Slang")
    def test_top(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            dm_idle.run(out)
            self.assertEqual(
                (out / "banks.csv").read_text(), (dm_idle.HERE / "expected.csv").read_text()
            )
            self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 2)
            self.assertEqual(
                (out / "request.csv").read_bytes(), (dm_idle.HERE / "request.csv").read_bytes()
            )
            self.assertEqual((out / "request.log").read_text().count("no model found: SUCCESS!"), 1)
            self.assertEqual(samples(out / "stale_read.vcd", "valid"), [1])
            self.assertEqual(samples(out / "stale_write.vcd", "valid"), [0, 0, 1])
            self.assertEqual((out / "lane.log").read_text().count("no model found: SUCCESS!"), 5)
            self.assertEqual((out / "lane.csv").read_bytes(), (dm_idle.HERE / "lane.csv").read_bytes())
            for kind, prior, payload, after in (
                ("clear", 1, 0, 0), ("activate", 0, 3, 1), ("set", 1, 3, 3)
            ):
                with self.subTest(kind=kind):
                    trace = out / f"{kind}.vcd"
                    # A stale reserved bit can change the word without activating DM.
                    request = (0x10 << 34) | (2 << 32) | payload
                    self.assertEqual(samples(trace, "control"), [prior])
                    self.assertEqual(samples(trace, "request"), [request])
                    self.assertEqual(samples(trace, "next_control"), [after])
                    signals = ("sampled", "active", "accepted_write", "data_bit", "sampled_d", "changed")
                    self.assertEqual([samples(trace, signal)[-1] for signal in signals],
                                     [0, prior & 1, 1, payload >> 1, after >> 1, 1])
            for data, result in ((3, 3), (2, 0)):
                trace = out / f"write{data}.vcd"
                self.assertEqual(samples(trace, "control")[-5:], [0, 1, 1, data, result])
                self.assertEqual(samples(trace, "sampled")[-2:], [1, result >> 1])
                self.assertEqual(samples(trace, "valid")[-5:], [1, 0, 1, 0, 0])
                self.assertEqual(samples(trace, "ready")[-5::2][:2], [1, 1])


if __name__ == "__main__":
    unittest.main()
