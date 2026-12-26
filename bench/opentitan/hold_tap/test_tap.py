import unittest

if __package__:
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


if __name__ == "__main__":
    unittest.main()
