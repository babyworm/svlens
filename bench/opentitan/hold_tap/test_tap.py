import unittest
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import tap
else:
    import tap


class ConeTest(unittest.TestCase):
    def setUp(self):
        # Source reset 2 controls the asynchronous load of Q=3.
        # D=7 depends on the prestate and TMS=4, packed beside 2 on a bus.
        self.drivers = {
            3: ({"type": "$aldff", "connections": {"Q": [3], "ALOAD": [2], "D": [7]}}, 0),
            5: ({"type": "$buf", "connections": {"A": [2, 4], "Y": [6, 5]}}, 1),
            7: ({"type": "$mux", "connections": {"A": [3], "B": [5], "S": [4], "Y": [7]}}, 0),
        }

    def test_reference_requires_one_open_control_warning(self):
        ref = [{"source": "rst", "dest": "tap"}]
        hold = {"status": "unproven", "async_control_cut": True}
        row = dict(ref[0], category="VIOLATION", hold_check=hold)
        tap.compare(ref, [row])
        for rows in ([], [row, row], [dict(row, category="INFO")], [dict(row, dest="other")],
                     [dict(row, hold_check={"status": "unproven"})],
                     [dict(row, hold_check=dict(hold, status="proven"))]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                tap.compare(ref, rows)

    def test_state_is_free_and_reset_is_outside_d(self):
        bits = tap.support(self.drivers, {2, 4}, [7])
        self.assertEqual(bits, {7, 3, 5, 4})

    def test_reset_copy_on_any_mux_pin_is_visible(self):
        for port in ("A", "B", "S"):
            with self.subTest(port=port):
                self.setUp()
                self.drivers[7][0]["connections"][port] = [2]
                self.assertIn(2, tap.support(self.drivers, {2, 4}, [7]))

    def test_packed_tms_and_trst_mux_uses_only_its_lane_and_common_select(self):
        self.drivers[8] = (
            {"type": "$mux", "connections": {"A": [2, 3], "B": [2, 4], "Y": [9, 8], "S": [10]}},
            1,
        )
        self.assertEqual(tap.support(self.drivers, {2, 4, 10}, [8]), {3, 4, 8, 10})

    def test_unknown_or_missing_driver_fails_closed(self):
        with self.assertRaises(ValueError):
            tap.support(self.drivers, set(), [7])
        self.drivers[5][0]["type"] = "$unknown"
        with self.assertRaises(ValueError):
            tap.support(self.drivers, {2, 4}, [7])

    def test_complete_inventory_keeps_both_original_endpoints(self):
        for path in tap.TAPS:
            names = tap.destinations(path, full=True)
            self.assertEqual(len(set(names)), 13)
            self.assertEqual(tap.destinations(path, full=False), [path + ".tap_state_q"])
            self.assertIn(path + ".tap_state_q", names)
            self.assertIn(path + ".tdo_oe_o", names)
            self.assertIn(path.rsplit(".", 1)[0] + ".data_q", names)

    def test_a_reset_on_d_or_clock_is_not_reset_only(self):
        pins = {"D": [7], "CLK": [4], "ALOAD": [2]}
        self.assertIn(2, tap.reset_only(self.drivers, {2, 4}, pins, 2)["ALOAD"])
        for pin, bit in (("D", 2), ("CLK", 2), ("ALOAD", 4)):
            with self.subTest(pin=pin), self.assertRaises(ValueError):
                tap.reset_only(self.drivers, {2, 4}, {**pins, pin: [bit]}, 2)

    def test_split_register_checks_all_lanes_and_both_controls(self):
        for q, d in [(3, 7), (8, 4)]:
            self.drivers[q] = ({"type": "$aldff", "parameters": {"CLK_POLARITY": "1", "ALOAD_POLARITY": "0"},
                                "connections": {"Q": [q], "D": [d], "AD": ["0"], "CLK": [4], "ALOAD": [2]}}, 0)
        self.assertEqual(tap.data_inputs(self.drivers, [3, 8], [4], [2], 0), [7, 4])
        for q in ([], [3, 3], [3, 9]):
            with self.subTest(q=q), self.assertRaises(ValueError):
                tap.data_inputs(self.drivers, q, [4], [2], 0)
        second = self.drivers[8][0]["connections"]
        for pin, bit in (("CLK", 9), ("ALOAD", 4), ("AD", 2), ("AD", "x")):
            with self.subTest(pin=pin, bit=bit), self.assertRaises(ValueError):
                saved, second[pin] = second[pin], [bit]
                try:
                    tap.data_inputs(self.drivers, [3, 8], [4], [2], 0)
                finally:
                    second[pin] = saved

    def test_memory_needs_a_clocked_write_and_a_reset_free_address(self):
        read = {"type": "$memrd_v2", "parameters": {"MEMID": "fifo", "CLK_ENABLE": "0"},
                "connections": {"ADDR": [4], "EN": ["1"], "ARST": ["0"], "SRST": ["0"], "DATA": [8]}}
        write = {"type": "$memwr_v2", "parameters": {"MEMID": "fifo", "CLK_ENABLE": "1"}}
        self.drivers[8] = (read, 0)
        memories = tap.fixed_memories([read, write])
        self.assertEqual(memories, {"fifo"})
        self.assertFalse(tap.fixed_memories([read]))
        self.assertFalse(tap.fixed_memories([read, write, write]))
        write["parameters"]["CLK_ENABLE"] = "0"
        self.assertFalse(tap.fixed_memories([read, write]))
        with self.assertRaises(ValueError):
            tap.support(self.drivers, {2, 4}, [8])
        read["connections"]["ADDR"] = [2]
        self.assertIn(2, tap.support(self.drivers, {2, 4}, [8], memories))


if __name__ == "__main__":
    unittest.main()
