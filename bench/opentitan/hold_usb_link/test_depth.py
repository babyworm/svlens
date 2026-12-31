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

    def test_offset_data_hold_is_independent_of_stage2_value(self):
        trace = {"sys_before_usb": [1, 0, 1, 0, 1, 0], "link_q": [1, 1, 2, 2, 2, 2],
                 "stage1": [6, 1, 1, 2, 2, 2], "stage2": [7, 6, 6, 1, 1, 2],
                 "late_capture": [0, 0, 1, 0, 0, 0], "changed_capture": [0, 0, 1, 0, 0, 0]}
        depth.check_offset(trace)
        for name, index in (("sys_before_usb", 1), ("link_q", 1), ("stage1", 2),
                            ("stage2", 1), ("stage2", 4), ("stage2", 5),
                            ("late_capture", 2), ("changed_capture", 2)):
            bad = trace[name].copy()
            bad[index] ^= 1
            with self.subTest(name=name, index=index), self.assertRaises(ValueError):
                depth.check_offset({**trace, name: bad})

    @unittest.skipUnless(shutil.which("yosys") and usb_link.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_earlgrey_depth(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            usb_link.generate(out)
            depth.run(out)
            self.assertEqual((out / "depth.csv").read_bytes(), (usb_link.HERE / "depth.csv").read_bytes())
            for steps in (51, 3):
                self.assertIn("stage2", (out / f"depth{steps}.vcd").read_text())
            self.assertIn("late_capture", (out / "offset.vcd").read_text())
            (out / "status.csv").write_text("")
            with self.assertRaisesRegex(ValueError, "status"):
                depth.run(out)
            self.assertFalse((out / "depth.csv").exists())
            self.assertFalse((out / "offset.vcd").exists())
