"""Check the independent sender proof and the selected SPI transaction."""

import re
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import readbuf
else:
    import readbuf


def samples(path, name):
    wave = path.read_text()
    key = re.search(r"\$var wire \d+ (\S+) \\" + name + " ", wave)[1]
    return [
        int(word or bit, 2)
        for word, bit in re.findall(rf"^(?:b([01]+) |([01])){re.escape(key)}$", wave, re.MULTILINE)
    ]


class ReadbufTest(unittest.TestCase):
    @unittest.skipUnless(readbuf.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Slang")
    def test_top(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            readbuf.run(out)
            self.assertEqual((out / "banks.csv").read_text(), (readbuf.HERE / "expected.csv").read_text())
            self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 2)
            wave = out / "selected.vcd"
            self.assertEqual(samples(wave, "idx")[-3:], [0, 1, 1])
            self.assertEqual(samples(wave, "flip")[-3:], [1, 0, 0])
            self.assertEqual(samples(wave, "main_st")[-3:], [4, 0, 0])
            self.assertEqual(samples(wave, "count")[-3], 33)
            self.assertEqual(samples(wave, "address")[-3], 1023)
            self.assertEqual(samples(wave, "csb")[-3:], [0, 1, 1])


if __name__ == "__main__":
    unittest.main()
