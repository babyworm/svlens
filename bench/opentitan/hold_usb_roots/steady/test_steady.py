# SPDX-License-Identifier: MIT
"""Independent cadence checks and optional wiring mutations on the extracted DUT."""

import json
import os
import shutil
import unittest
from math import gcd
from pathlib import Path

from bench.opentitan.hold_flash.flash import index
from bench.opentitan.hold_usb_roots.steady import steady


class Timing(unittest.TestCase):
    def test_feedback_matches_both_ack_extremes(self):
        self.assertEqual(steady.bounds(), ({1, 2, 3, 4}, {2, 3, 4}))

    def test_no_relevant_coincidences_and_two_main_rises(self):
        # First valid raw edges in the ideal and timed AST replays.
        for io, main, usb, i, m, u in ((100, 96, 200, 2280150, 2280147, 2280348),
                                       (10416, 10000, 21112, 260014608, 260015000, 260024836)):
            self.assertNotEqual((i - m) % gcd(io, main), 0)
            self.assertNotEqual((i - u) % gcd(io, usb), 0)
            self.assertGreater(2 * io, 2 * main)
            self.assertLessEqual(4 * io, 2 * usb)

    @unittest.skipUnless(shutil.which("z3"), "needs Z3")
    def test_relaxing_main_period_breaks_two_edge_bound(self):
        script = (steady.HERE / "timing.smt2").read_text()
        self.assertEqual(steady.solve(script)[:4], ["sat", "unsat", "unsat", "unsat"])
        relaxed = script.replace("(< M I)", "(> M I)")
        self.assertEqual(steady.solve(relaxed)[:2], ["sat", "sat"])
        fast_usb = script.replace("(<= (* 2 I) U)", "(< U I)")
        self.assertEqual(steady.solve(fast_usb)[3], "sat")

    @unittest.skipUnless(shutil.which("z3"), "needs Z3")
    def test_adjacent_samples_exclude_a_three_update_gap(self):
        script = (steady.HERE / "timing.smt2").read_text()
        self.assertEqual(steady.solve(script)[4:], ["sat", "sat", "sat", "unsat"])
        relaxed = script.replace("(<= (* 2 I) U)", "(= U I)")
        self.assertEqual(steady.solve(relaxed)[-1], "sat")


@unittest.skipUnless(os.getenv("USB_STEADY_NET"), "set USB_STEADY_NET to the generated net.json")
class Wiring(unittest.TestCase):
    def setUp(self):
        self.path = Path(os.environ["USB_STEADY_NET"])
        self.top = json.loads(self.path.read_bytes())["modules"]["dut"]
        self.drivers = index(self.top)
        self.ports = {k: v["bits"] for k, v in self.top["ports"].items()}
        steady.project(self.top)

    def test_bypass_main_synchronizer(self):
        cell = self.drivers[self.ports["clk_main_en"][0]][1]
        cell["connections"]["D"] = self.ports["pwr_clk_o"]
        with self.assertRaises(ValueError):
            steady.project(self.top)

    def test_wrong_usb_enable_reset(self):
        q = self.ports["clk_usb_peri_sw_en"][0]
        for _ in range(2):
            q = self.drivers[q][1]["connections"]["D"][0]
        self.drivers[q][1]["parameters"]["ARST_VALUE"] = "0"
        with self.assertRaises(ValueError):
            steady.project(self.top)

    def test_changed_receiver_lane(self):
        _, cell, lane = self.drivers[self.ports["first_q"][0]]
        cell["connections"]["D"][lane] = self.ports["link_q"][1]
        with self.assertRaises(ValueError):
            steady.project(self.top)

    @unittest.skipUnless(shutil.which("z3"), "needs Z3")
    def test_word_change_does_not_require_bit_zero_to_stay_changed(self):
        net = (self.path.parent / "core.smt2").read_text()
        # The late word changes in all three time windows. At bit 0 the
        # projection admits both a return to 0 and a captured 1.
        self.assertEqual(steady.solve(steady.flags(net, 6)), ["sat", "unsat", "unsat", "unsat", "sat", "sat"])
        self.assertEqual(steady.solve(steady.flags(net, 5)), ["sat", "unsat", "unsat", "unsat"])

    @unittest.skipUnless(shutil.which("z3"), "needs Z3")
    def test_static_override_permits_a_counterexample(self):
        net = self.path.with_name("core.smt2").read_text()
        self.assertEqual(steady.solve(steady.samples(net, 6)), ["sat", "unsat"])
        self.assertEqual(steady.solve(steady.samples(net, 6, override=True)), ["sat", "sat"])


if __name__ == "__main__":
    unittest.main()
