"""Guard against scoring a missing edge, wrong FF or unknown as quiet."""

import unittest

if __package__:
    from . import usb_clocks as replay
else:
    import usb_clocks as replay


class ReplayTests(unittest.TestCase):
    def setUp(self):
        self.rows = {r["name"]: r for r in replay.labels()}

    def test_different_sample_phases(self):
        self.assertEqual(replay.edge_times(self.rows["before"], "U")[14], 2927)
        self.assertEqual(replay.edge_times(self.rows["before"], "S")[7], 2929)
        self.assertEqual(replay.edge_times(self.rows["after"], "U")[14], 2931)
        self.assertEqual(replay.edge_times(self.rows["pause_io"], "S")[-2:], [2529, 4529])

    def test_boot_has_two_leaf_synchronizers(self):
        # Each reset Q rises after its second clock. The next edge is active.
        releases = [("P", 350), ("RU", 748), ("RS", 1150)]
        replay.check_boot(self.rows["before"], releases)
        for row, events in (("after", releases), ("wait_lc", releases), ("before", releases[:-1])):
            with self.assertRaises(ValueError):
                replay.check_boot(self.rows[row], events)

    def test_missing_edge_and_alias(self):
        row = self.rows["before"]
        # Two independent receiver stages. The first capture follows USB edge 15.
        events = [(t, "U", int(6 < n <= 12), int(14 <= n <= 19), int(15 <= n <= 20))
                  for n, t in enumerate(replay.edge_times(row, "U"), 1)]
        events += [(t, "S", int(8 <= n <= 10), int(9 <= n <= 11))
                   for n, t in enumerate(replay.edge_times(row, "S"), 1)]
        self.assertEqual(replay.score(row, sorted(events)), (24, 12, 2, 15, 2, 2))
        paused = self.rows["pause_io"]
        gap = [e for e in events if e[1] == "U"] + [(t, "S", 0, 0) for t in replay.edge_times(paused, "S")]
        self.assertEqual(replay.score(paused, sorted(gap)), (24, 8, 2, 0, 1, 0))
        with self.assertRaises(ValueError):
            replay.score(row, sorted(events[:-1]))
        events[-5] = (2929, "S", 1, 1)
        with self.assertRaises(ValueError):
            replay.score(row, sorted(events))

    def test_unknown_or_duplicate_driver(self):
        buf = {"type": "$buf", "port_directions": {"Y": "output"}, "connections": {"Y": [2]}}
        for cells in ({}, {"a": buf, "b": buf}):
            with self.assertRaisesRegex(ValueError, "driver"):
                replay.cone({"cells": cells, "memories": {}}, {}, {"link": [2]})

    def test_mux_lane_keeps_select(self):
        mux = {"type": "$mux", "parameters": {"WIDTH": "10"},
               "port_directions": {"Y": "output", "A": "input", "B": "input", "S": "input"},
               "connections": {"Y": [8, 9], "A": [3, 4], "B": [5, 6], "S": [7]}}
        top = {"cells": {"mux": mux}, "memories": {}}
        pins = {"a": [4], "b": [6], "sel": [7]}
        cell = replay.cone(top, pins, {"q": [9]})["cells"]["mux"]
        self.assertEqual(cell["connections"], {"Y": [9], "A": [4], "B": [6], "S": [7]})
        self.assertEqual(int(cell["parameters"]["WIDTH"], 2), 1)
