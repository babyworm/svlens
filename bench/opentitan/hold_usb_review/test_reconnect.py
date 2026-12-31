"""Exercise positive, negative and initial-state-sensitive controls."""

import unittest

if __package__:
    from . import reconnect
else:
    import reconnect


class ReconnectTests(unittest.TestCase):
    def test_edge_order_and_prefix(self):
        plans = {row["name"]: reconnect.schedule(row) for row in reconnect.labels()}
        self.assertEqual(len(plans), 9)
        self.assertEqual(plans["nominal"], [(1, 0, 0), (1, 0, 0), (0, 1, 0)] * 3 +
                         [(1, 0, 1), (1, 0, 1), (0, 1, 0)] * 3 +
                         [(1, 0, 0), (1, 0, 0), (0, 1, 0)] * 2)
        self.assertEqual(plans["same_edge"][-2:], [(0, 1, 0), (1, 1, 0)])
        self.assertEqual(plans["rise"][-3:], [(0, 1, 0), (1, 0, 0), (0, 1, 0)])

    def test_reject_malformed_coverage(self):
        row = next(iter(reconnect.labels()))
        for bad in [{"first": "9", "next": "9"}, {"order": "future"}, {"highs": "0"},
                    {"first": "7", "next": "9", "order": "periodic"}]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                reconnect.schedule({**row, **bad})

    def test_expected_columns(self):
        names = set()
        for row in reconnect.labels():
            names.add(row["name"])
            if row["name"] in {"short_low", "early"}:
                self.assertEqual(row["first_q_for_quiet"], "1" if row["name"] == "short_low" else "0")
            else:
                self.assertEqual(row["first_q_for_quiet"], "")
            for field in ("late", "changed"):
                self.assertIn(row[field], ("0", "1", "both"))
        self.assertEqual(len(names), 9)

    def test_pad_lane_rejects_a_wrong_source_or_a_gate(self):
        cell = {"type": "$buf", "port_directions": {"A": "input", "Y": "output"},
                "connections": {"A": [13], "Y": [24]}}
        top = {"cells": {"b": cell}, "ports": {"dio_in_i": {"bits": list(range(24))}},
               "netnames": {"u_usbdev.cio_sense_i": {"bits": [24]}}}
        reconnect.check_dio(top)
        for kind, lane in [("$buf", 12), ("$not", 13), ("$buf", 24)]:
            cell["type"] = kind
            cell["connections"]["A"] = [lane]
            with self.subTest(kind=kind, lane=lane), self.assertRaises(ValueError):
                reconnect.check_dio(top)

    def test_report_requires_one_copy_per_lane(self):
        lanes = [{"source_select": f"[{i}]", "dest_select": f"[{11 + i}]", "guarded": False}
                 for i in range(3)]
        row = {"source": "top_earlgrey.u_usbdev.usbdev_impl.u_usbdev_linkstate.link_state_q",
               "dest": "top_earlgrey.u_usbdev.cdc_usb_to_sys.u_sync_1.q_o",
               "rule": "Ac_cdc04", "hold_check": {"status": "unproven", "copy_lanes": lanes}}
        self.assertEqual(reconnect.compare([row])["data_hold"], "unproven")
        for candidates in ([], [row, row], [{**row, "hold_check": {"copy_lanes": lanes[:-1]}}],
                           [{**row, "hold_check": {"copy_lanes": lanes + lanes[:1]}}]):
            with self.assertRaises(ValueError):
                reconnect.compare(candidates)
        lanes[-1]["guarded"] = True
        with self.assertRaises(ValueError):
            reconnect.compare([row])


if __name__ == "__main__":
    unittest.main()
