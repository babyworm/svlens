"""Reject spurious clock-valid matches and misidentified USB captures."""

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.hold_usb_ast import ast_wave as ast


class AstTests(unittest.TestCase):
    def test_valid_requires_two_source_edges(self):
        for count, valid in ((0, 0), (1, 0), (2, 1), (12, 1)):
            ast.check_valid("usb", count, valid, 50)
            with self.assertRaisesRegex(ValueError, "usb"):
                ast.check_valid("usb", count, 1 - valid, 50)

    def test_raw_schedule_and_faults(self):
        self.assertEqual(ast.relation(True, True, 1, 1), "same")
        self.assertEqual(ast.relation(True, False, 0, 1), "forced_low")
        self.assertEqual(ast.relation(True, False, 1, 0), "forced_high")
        for inputs in ((False, True, 1, 1), (True, False, 1, 1), (True, True, 1, 0)):
            with self.assertRaises(ValueError):
                ast.relation(*inputs)

    def test_no_initial_unknown_to_zero_edge_in_por_count(self):
        # The first valid falling AON edge is at 12.5 us. An X-to-zero
        # transition at time zero would move the entire test 5 us earlier.
        rises = [10_000_000, 15_000_000, 20_000_000, 25_000_000, 30_000_000]
        ast.check_por(rises, 22_501_146, 30_000_000)
        for pad, reset in ((17_501_146, 25_000_000), (22_501_146, 25_000_000)):
            with self.assertRaisesRegex(ValueError, "POR"):
                ast.check_por(rises, pad, reset)

    def test_vcd_signature_uses_names_and_keeps_unknown_bits(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test.vcd"

            def sign(symbol, token="x0", time=14):
                path.write_text(f"$timescale 1ps $end\n$var wire 2 {symbol} q [1:0] $end\n"
                                f"$enddefinitions $end\n#0\nb00 {symbol}\n#{time}\nb{token} {symbol}\n")
                return ast.signature(path, {"q"})

            self.assertEqual(sign("#"), sign("Z!"))
            self.assertNotEqual(sign("#"), sign("#", "x1"))
            self.assertNotEqual(sign("#"), sign("#", time=15))
            with self.assertRaises(ValueError):
                ast.signature(path, {"missing"})

    def test_receiver_reads_prior_source_and_prior_ff1(self):
        old = {"clk_usb": 0, "clk_sys": 0, "rst_sys_n": 1, "link_q": 1, "first_q": 0, "second_q": 0}
        correct = {**old, "clk_sys": 1, "first_q": 1}
        ast.check_sample(old, correct, 100)
        for key, value in (("first_q", 0), ("second_q", 1), ("clk_sys", 0), ("clk_usb", 1)):
            with self.assertRaises(ValueError):
                ast.check_sample(old, {**correct, key: value}, 100)

    def test_return_before_capture_keeps_both_source_times(self):
        def frames(path, names):
            yield 0, dict.fromkeys(names, "0")
            yield 1, {"rst_ni": "1", "rst_usb_n": "1", "rst_sys_n": "1"}
            yield 2, {"observing": "1"}
            yield 3, {"clk_sys": "1"}
            yield 4, {"clk_sys": "0"}
            yield 5, {"clk_usb_i": "1", "clk_usb": "1", "link_q": "1"}
            yield 6, {"clk_usb_i": "0", "clk_usb": "0"}
            yield 7, {"clk_usb_i": "1", "clk_usb": "1", "link_q": "0", "pwrmgr_ast_rsp_i": "10"}
            yield 9, {"clk_sys": "1"}
            yield 4_800_002, {}

        def buffered(path, names):
            for t, delta in frames(path, names):
                if "buffered_usb" in names and "clk_usb_i" in delta:
                    delta["buffered_usb"] = delta["clk_usb_i"]
                yield t, delta

        with patch.object(ast, "updates", buffered):
            _, _, windows = ast.measure("paused")
        self.assertEqual(windows, [(3, "5|7", 9, 2, 0, 0, 0)])
        with patch.object(ast, "updates", frames), self.assertRaisesRegex(ValueError, "buffered"):
            ast.measure("stuck USB buffer")
