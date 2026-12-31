import unittest

if __package__:
    from . import plic
else:
    import plic


class GatewayTest(unittest.TestCase):
    def setUp(self):
        self.nets = {
            "intr_vector": [80, 81, 82, 83],
            "intr_pair": [31, 32],
            "intr_comb": [57],
            plic.GW + "src_i": [11, 12, 13, 14],
            plic.GW + "src_q": [21, 22, 23, 24],
            plic.GW + "clk_i": [9],
            plic.GW + "rst_ni": [10],
            "u_a.q": [31, 32],
            "u_b.enable": [51],
            "u_b.pending": [52],
        }
        self.cells = {}

        def add(kind, **ports):
            self.cells[len(self.cells)] = {
                "type": kind,
                "connections": ports,
                "port_directions": {k: "output" if k in ("Q", "Y") else "input" for k in ports},
            }

        add("$buf", A=["0", 31, 32, 57], Y=[80, 81, 82, 83])
        add("$buf", A=[80, 81, 82, 83], Y=[11, 12, 13, 14])
        add("$aldff", Q=[31, 32], CLK=[8])
        add("$aldff", Q=[51], CLK=[9])
        add("$aldff", Q=[52], CLK=[9])
        add("$and", A=[51], B=[52], Y=[57])
        add("$aldff", Q=[21, 22, 23, 24], D=[11, 12, 13, 14], CLK=[9], ALOAD=[10], AD=["0"] * 4)
        self.cells[6]["parameters"] = {"CLK_POLARITY": "1", "ALOAD_POLARITY": "0"}

    def extract(self):
        return plic.extract(
            {"netnames": {k: {"bits": v} for k, v in self.nets.items()}, "cells": self.cells}
        )

    def test_tie_and_packed_lanes_and_mask(self):
        rows = self.extract()
        self.assertEqual([r["plic_id"] for r in rows], [1, 2, 3, 3])
        self.assertEqual([r["source_bit"] for r in rows], [0, 1, 0, 0])
        self.assertEqual([r["logic"] for r in rows], ["wire", "wire", "and", "and"])
        self.assertEqual([r["same_clock_net"] for r in rows], [False, False, True, True])
        self.assertEqual(
            {r["source"] for r in rows[2:]}, {"top_earlgrey.u_b.enable", "top_earlgrey.u_b.pending"}
        )

    def test_wrong_lane_reset_or_enable_is_rejected(self):
        for port, wrong in [("D", [11, 13, 12, 14]), ("ALOAD", [55]), ("EN", [55])]:
            with self.subTest(port=port):
                self.setUp()
                self.cells[6]["connections"][port] = wrong
                with self.assertRaises(ValueError):
                    self.extract()

    def test_missing_pair_survives_report_join(self):
        rows = self.extract()
        crossing = {"source": rows[2]["source"], "dest": rows[2]["dest"]}
        obs = plic.compare(rows, [crossing])
        self.assertEqual(len(obs), 3)
        self.assertEqual([r["matches"] for r in obs], [0, 1, 0])
        self.assertEqual(obs[0]["plic_ids"], "1 2")

    def test_no_control_match_is_unscored_and_duplicates_are_visible(self):
        rows = self.extract()
        pair = {
            "source": rows[0]["source"],
            "dest": rows[0]["dest"],
            "direct_capture": True,
            "hold_check": {"status": "unproven"},
        }
        control = dict(pair, dest=pair["dest"].replace("src_q", "ia"))
        first = plic.compare(rows, [pair, control, control])[0]
        self.assertTrue(first["direct_capture"])
        self.assertEqual(first["hold_status"], "unproven")
        self.assertEqual(first["ia_matches"], 2)
        self.assertIsNone(first["ia_direct"])
        self.assertIsNone(first["ip_o_direct"])

    def test_reserved_zero_and_gateway_routing(self):
        self.cells[1]["connections"]["A"] = [80, 82, 81, 83]
        with self.assertRaises(ValueError):
            self.extract()
        self.cells[1]["connections"]["A"] = [81, 81, 82, 83]
        with self.assertRaises(ValueError):
            self.extract()

    def test_unsupported_upstream_logic_is_rejected(self):
        self.cells[5]["type"] = "$or"
        with self.assertRaises(ValueError):
            self.extract()


if __name__ == "__main__":
    unittest.main()
