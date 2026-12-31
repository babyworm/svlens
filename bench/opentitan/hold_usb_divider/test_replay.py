# SPDX-License-Identifier: MIT
"""Cross-check the replay data against the actual divided-clock RTL."""

import os
import shutil
import tempfile
import unittest
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import replay
else:
    import replay


class DividerTests(unittest.TestCase):
    def test_first_capture_and_later_captures_need_different_parent_counts(self):
        self.assertEqual(replay.parent_edges(1), 2)
        self.assertEqual(replay.parent_edges(5), 18)
        with self.assertRaises(ValueError):
            replay.parent_edges(0)

    @unittest.skipUnless(os.environ.get("SVLENS") and shutil.which("iverilog") and shutil.which("vvp"),
                         "requires SVLENS, Icarus and vvp")
    def test_icarus_and_logical_inputs(self):
        with tempfile.TemporaryDirectory() as name:
            out = Path(name)
            rows = replay.run(out, Path(os.environ["SVLENS"]), require_generated=True)
            for gates in range(3):
                modes = {r["mode"]: r for r in rows if r["gates"] == gates}
                self.assertEqual(modes["expanded"]["observed"], "S" * 9 + "D")
                self.assertEqual(modes["one_edge"]["observed"], "S" * 9)
                self.assertEqual(modes["continuous"]["observed"], "SDSSDSSDSSDSSD")
                self.assertEqual(modes["continuous"]["previous_fs"], 150416658)
                self.assertEqual(modes["continuous"]["stage1_fs"], 192083322)
                self.assertEqual(modes["continuous"]["stage2_fs"], 233749986)
                self.assertIsNone(modes["short"]["change_fs"])
                if gates:
                    self.assertEqual(modes["closed"]["observed"], "S" * 9)
                for mode in modes:
                    self.assertGreater((out / f"gates{gates}" / mode / "rtl.vcd").stat().st_size, 0)

            divided = out / "gates2" / "divided"
            hold = replay.find_hold(divided)
            meta = hold["divider_replay"]
            for change in ({"ticks": [{"step": 9, "parent_edges": 2}]},
                           {"ticks": [{"step": 10, "parent_edges": 1}]},
                           {"generated_event": "negedge"}, {"parent_clock": "usb_divider.usb_clk"},
                           {"folded_gates": 1}, {"reset_active": 1}, {"side": "source"}):
                with self.subTest(change=change), self.assertRaises(ValueError):
                    replay.read_steps(divided, dict(hold, divider_replay={**meta, **change}), gates=2)
            path = divided / hold["vcd"]
            wave = path.read_text()
            for before, after in (("b0 c\n", "b1 c\n"), (f"b{2:032b} c\n", "b1 c\n"),
                                  (f"b{0:032b} c\n", "bx c\n"), ("parent_edges $end", "parents $end")):
                self.assertIn(before, wave)
                path.write_text(wave.replace(before, after, 1))
                with self.subTest(before=before), self.assertRaises(ValueError):
                    replay.read_steps(divided, hold, gates=2)
            path.write_text(wave)

            cut = out / "gates0" / "effective"
            hold = replay.find_hold(cut)
            path = cut / hold["vcd"]
            wave = path.read_text()
            for before, after in (("1e4", "0e4"), ("#90\n", "#91\n"), ("#10\n", "#10\n0e1\n1e1\n")):
                self.assertIn(before, wave)
                path.write_text(wave.replace(before, after, 1))
                with self.assertRaises(ValueError):
                    replay.read_steps(cut, hold)
            path.write_text(wave)
            with self.assertRaises(ValueError):
                replay.read_steps(cut, dict(hold, vcd_capture_step=9))
            broken = replay.read_steps(cut, hold)
            broken.states[0]["first_q"] = "0"
            usb = [tuple(map(int, line.split()[1:]))
                   for line in (out / "gates0/expanded/vvp.log").read_text().splitlines() if line.startswith("U ")]
            with self.assertRaisesRegex(ValueError, "first_q"):
                replay.check_states(broken, usb)
            path.write_text(wave.split("#95\n")[0])
            with self.assertRaises(ValueError):
                replay.read_steps(cut, hold)


if __name__ == "__main__":
    unittest.main()
