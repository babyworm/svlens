"""Check depth boundaries and the exact two-stage arrival of a mixed USB sample."""

import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import depth, usb_link
else:
    import depth
    import usb_link


class DepthTest(unittest.TestCase):
    def test_mixed_sample_must_follow_both_stages(self):
        trace = {"link_q": [1, 2, 2], "link_d": [2, 2, 2], "take_new": [2, 0, 0],
                 "stage1": [1, 3, 2], "stage2": [1, 1, 3], "mixed": [0, 0, 1]}
        depth.check_trace(trace, 3)
        for signal, wrong in (("stage2", [1, 3, 2]), ("take_new", [1, 0, 0]), ("mixed", [0, 1, 1]),
                              ("take_new", [0, 2, 0, 0]), ("link_d", [1, 2, 2]), ("stage1", [1, 0, 2])):
            with self.subTest(signal=signal), self.assertRaises(ValueError):
                depth.check_trace({**trace, signal: wrong}, 3)

    @unittest.skipUnless(shutil.which("yosys") and usb_link.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_earlgrey_depth(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            usb_link.generate(out)
            depth.run(out)
            self.assertEqual((out / "depth.csv").read_bytes(), (usb_link.HERE / "depth.csv").read_bytes())
            for steps in (51, 3):
                self.assertIn("stage2", (out / f"depth{steps}.vcd").read_text())
            (out / "status.csv").write_text("")
            with self.assertRaisesRegex(ValueError, "status"):
                depth.run(out)
            self.assertFalse((out / "depth.csv").exists())
