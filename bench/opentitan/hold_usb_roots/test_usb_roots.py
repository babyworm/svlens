# SPDX-License-Identifier: MIT
"""Reject invented parent edges and premature release in the local USB clock replay."""

import shutil
import tempfile
import unittest
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import usb_roots as roots
else:
    import usb_roots as roots


has_rtl = (roots.GEN.exists() and roots.PRIM.exists() and
           shutil.which("iverilog") and shutil.which("vvp"))


class RootReplayTest(unittest.TestCase):
    def test_changed_events_are_not_equivalent(self):
        for profile, event, mutant in (
            ("asic_off", "por_aon", [37]),
            ("asic_off", "por_io", [1]),
            ("asic_off", "por_div", [4]),
            ("asic_off", "div_rise", [2, 6, 10, 14, 18, 22, 26, 30]),
            ("asic_off", "sys_rise", [16, 24, 28, 32]),
            ("asic_off", "sys_fall", [21, 26, 30]),
            ("asic_off", "usb_rise", list(range(4, 17))),
            ("asic_off", "step_on", [16]),
            ("ack_pulse", "stage1_on", [9]),
            ("ack_pulse", "step_on", [12]),
            ("ack_pulse", "step_off", [22]),
            ("ack_pulse", "sys_rise", [20, 24, 28, 32]),
            ("ack_pulse", "sys_rise", [18, 18, 20, 22, 24, 28, 32]),
        ):
            with self.subTest(profile=profile, event=event):
                events = roots.expected(profile)
                roots.verify(profile, events)
                events[event] = mutant
                with self.assertRaisesRegex(ValueError, event):
                    roots.verify(profile, events)

    def test_reject_incomplete_or_invalid_events(self):
        with self.assertRaisesRegex(ValueError, "incomplete"):
            roots.parse("event por_aon 38\n")
        for line in ("event sys_rise x", "event extra 2", "event por_io 1 2",
                     "event sys_rise 20\nevent sys_rise 20",
                     "event sys_rise 20\nevent sys_rise 18",
                     "event usb_rise 5\nevent div_fall 10"):
            with self.subTest(line=line), self.assertRaises(ValueError):
                roots.parse(line + "\ncomplete 38 32 16\n")


@unittest.skipUnless(has_rtl, "needs local RTL and Icarus")
class IcarusReplayTest(unittest.TestCase):
    def test_reject_wiring_mutations(self):
        rtl = (roots.HERE / "roots.sv").read_text()
        for original, mutant, failure in (
            (".rst_ni(por_io)", ".rst_ni(por_aon)", "asic_off por_div"),
            (".step_down_req_i(step == On)", ".step_down_req_i(ack == On)", "ack_pulse stage1_on"),
            (".en_i(en & sw)", ".en_i(1'b0)", "asic_off sys_rise"),
        ):
            with self.subTest(mutant=mutant), tempfile.TemporaryDirectory() as td:
                work = Path(td)
                bench = work / "mutant.sv"
                self.assertEqual(rtl.count(original), 1)
                bench.write_text(rtl.replace(original, mutant))
                roots.simulate(work, bench)
                with self.assertRaisesRegex(ValueError, failure):
                    roots.check(work)

    def test_rtl_and_read_only_recheck(self):
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            roots.simulate(work)
            roots.check(work)
            path = work / "asic_off.log"
            text = path.read_text()
            self.assertIn("event sys_rise 20\n", text)
            path.write_text(text.replace("event sys_rise 20\n", "event sys_rise 16\n"))
            with self.assertRaisesRegex(ValueError, "sys_rise"):
                roots.check(work)


if __name__ == "__main__":
    unittest.main()
