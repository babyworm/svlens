# SPDX-License-Identifier: MIT
import unittest
from unittest.mock import patch

from bench.opentitan.hold_usb_roots import usb_roots
from bench.opentitan.hold_usb_roots.receiver import proof
from bench.opentitan.hold_usb_roots.receiver import receiver as replay


class ReceiverTests(unittest.TestCase):
    def setUp(self):
        self.rows = {r["name"]: r for r in replay.labels()}

    def test_divider_against_isolated_rtl_profiles(self):
        io = list(range(10, 321, 10))
        for profile, at, width in (("asic_off", 0, 0), ("ack_pulse", 85, 120)):
            ref = usb_roots.expected(profile)
            toggles = [t // 10 for t in replay.divide(io, at, width)]
            self.assertEqual(toggles[::2], ref["div_rise"])
            self.assertEqual(toggles[1::2], ref["div_fall"])

    def test_labels_without_simulation(self):
        self.assertEqual(len(self.rows), 11)
        schedules = []
        for row in self.rows.values():
            with self.subTest(profile=row["name"]):
                edges = replay.reference(row)
                self.assertEqual(replay.summary(row, edges), row)
                if ticks := proof.schedule(edges):
                    schedules.append(tuple(ticks))
        self.assertEqual((len(schedules), len(set(schedules))), (10, 7))

    def test_missing_reset_history_and_unresolved_bits_fail(self):
        init = (0, {"rst_ni": "1", "first_q": "x"})
        reset = (5000, {"rst_ni": "0", "first_q": "0"})
        for trace, message in (([reset], "external reset"), ([init, (5000, {"rst_ni": "0"})], "Unknown first_q"),
                               ([init, reset, (6000, {"first_q": "x"})], "Unknown first_q")):
            with (patch.object(replay.ast.wave, "updates", return_value=trace),
                  self.assertRaisesRegex(ValueError, message)):
                replay.read("broken.vcd", ("rst_ni", "first_q"))

    def test_gate_opening_transfers_phase_to_reset_and_capture(self):
        before = replay.reference(self.rows["before"])
        gate = replay.reference(self.rows["gate"])
        for signal in ("pwr_clk_o", "clk_io_div4_en", "clk_usb", "link_q"):
            self.assertEqual(gate[signal], before[signal])
        for signal in ("clk_sys", "clk_status", "rst_sys_src_n", "rst_sys_n", "rst_usb_n"):
            self.assertEqual(gate[signal][0], before[signal][0] - 200)
        self.assertEqual(gate["first_q"][0], before["first_q"][0] + 200)

    def test_ignored_pulses_leave_both_clock_polarities_and_data_unchanged(self):
        baseline = replay.reference(self.rows["before"])
        for name in ("por", "miss"):
            other = replay.reference(self.rows[name])
            self.assertEqual({k for k in baseline if baseline[k] != other[k]}, {"ack"})

    def test_rejects_shortcuts_and_dropped_falling_edges(self):
        ref = replay.reference(self.rows["hit"])
        for key, mutant in (
            ("clk_fast", replay.reference(self.rows["miss"])["clk_fast"]),
            ("clk_usb", ref["clk_usb"][:1] + ref["clk_usb"][2:]),
            ("clk_sys", ref["clk_io_div4_en"] + ref["clk_sys"]),
            ("rst_usb_n", ref["rst_sys_n"]),
            ("first_q", ref["link_q"]),
            ("second_q", ref["first_q"]),
        ):
            with self.subTest(pin=key), self.assertRaisesRegex(ValueError, key):
                replay.compare(ref, {**ref, key: mutant})

    def test_missing_receiver_opportunity_differs_from_short_pulse(self):
        short = replay.reference(self.rows["short"])
        blocked = replay.reference(self.rows["wait_otp"])
        for key in ("clk_sys", "clk_usb", "first_q", "second_q"):
            self.assertEqual(short[key], blocked[key])
        self.assertTrue(short["rst_sys_n"])
        self.assertFalse(blocked["rst_sys_n"])
        self.assertTrue(proof.schedule(short))
        self.assertFalse(proof.schedule(blocked))

    def test_last_capture_does_not_create_an_extra_ff2_update(self):
        edges = replay.reference(self.rows["after"])
        self.assertEqual(edges["first_q"][-1], edges["clk_sys"][::2][-1])
        self.assertEqual(len(edges["first_q"]), 2)
        self.assertEqual(len(edges["second_q"]), 1)

    def test_sat_schedule_uses_passed_edges_and_a_previous_active_sample(self):
        for name, previous, capture in (("before", 13, 15), ("gate", 14, 16), ("tight", 14, 15)):
            edges = replay.reference(self.rows[name])
            ticks = proof.schedule(edges)
            usb = 0
            samples = []
            for u, s, _ in ticks:
                usb += u
                if s:
                    samples.append(usb)
            self.assertEqual(samples[-2:], [previous, capture])
            self.assertEqual([v for u, _, v in ticks if u], [0] * 6 + [1] * 6 + [0] * (capture - 12))
        with self.assertRaisesRegex(ValueError, "reset"):
            proof.schedule({**edges, "rst_sys_n": [replay.START + 1]})
        for system in ([15, 16], [0], [16]):
            with self.assertRaises(ValueError):
                proof.interval(list(range(1, 16)), system)

    def test_rejects_unknown_or_invalid_encoding(self):
        for key, bits in (("ack", "0"), ("ack", "1x10"), ("clk_sys", "z"), ("link_q", "11")):
            with self.subTest(pin=key), self.assertRaisesRegex(ValueError, key):
                replay.level(key, bits)


if __name__ == "__main__":
    unittest.main()
