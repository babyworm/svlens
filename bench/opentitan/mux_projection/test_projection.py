"""Test the audit without an Earlgrey checkout or an HDL front end."""

import copy
import json
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import check_projection as oracle
else:
    import check_projection as oracle


def circuit():
    nodes, nets, cells = [], {}, {}
    for name, bit in (("a", 2), ("b", 3), ("data", 4)):
        nets[name] = {"bits": [bit]}
    for line, (name, q, d, clk) in enumerate(
        (("high", 5, 4, "a"), ("low", 6, 4, "a"), ("sel", 7, 4, "a"), ("capture", 8, 9, "b")), 1
    ):
        site = {"src": f"demo.sv:{line}.1"}
        nets[name] = {"bits": [q], "attributes": site}
        nodes.append(
            {
                "name": "top." + name,
                "file": "demo.sv",
                "line": line,
                "width": 1,
                "clock": "top." + clk,
                "edge": "posedge",
                "domain": clk,
            }
        )
        cells[name] = {
            "type": "$dff",
            "connections": {"CLK": nets[clk]["bits"], "D": [d], "Q": [q]},
            "port_directions": {"CLK": "input", "D": "input", "Q": "output"},
            "parameters": {"CLK_POLARITY": "1"},
            "attributes": site,
        }
    cells["mux"] = {
        "type": "$mux",
        "connections": {"A": [6, 5], "B": ["0", 6], "S": [7], "Y": [9, 10]},
        "port_directions": {"A": "input", "B": "input", "S": "input", "Y": "output"},
    }
    net = {
        "netnames": nets,
        "cells": cells,
        "ports": {name: {"bits": nets[name]["bits"], "direction": "input"} for name in ("a", "b", "data")},
    }
    return nodes, net


class Projection(unittest.TestCase):
    def setUp(self):
        nodes, self.net = circuit()
        self.before = {"nodes": nodes, "edges": [[0, 3, 2], [1, 3, 2, 1], [2, 3, 64]]}
        self.after = {"nodes": copy.deepcopy(nodes), "edges": [[1, 3, 2, 1]]}

    def run_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            before, after, net = (Path(tmp, s) for s in ("old.html", "new.html", "net.json"))
            for graph, path in ((self.before, before), (self.after, after)):
                path.write_text(
                    '<script id="network-data" type="application/json">' + json.dumps(graph) + "</script>"
                )
            net.write_text(json.dumps({"modules": {"top": self.net}}))
            return oracle.audit(before, after, net, "top")

    def test_removed_unused_lane_and_lost_active_selector(self):
        self.after["nodes"].reverse()
        self.after["edges"] = [[2, 0, 2, 1]]
        got = self.run_check()
        self.assertEqual(got["pairs"]["removed_missing"], {"absent": 1})
        self.assertEqual(got["pairs"]["removed_partial"], {"candidate": 1})
        self.assertEqual(got["pairs"]["retained"], {"candidate": 1})
        extra = got["async_on_d_en_absent"]
        self.assertEqual(extra["details"], {"removed_missing": {"absent/exact": 1}})

    def capture(self, kind, **ports):
        # The report names one bit of a two-bit cell. D sees only a top input.
        ff = self.net["cells"]["capture"]
        ff["type"] = kind
        ff["connections"].update(Q=[8, 11], D=[4, 4], **ports)
        ff["port_directions"].update(dict.fromkeys(ports, "input"))

    def test_load_control_and_lane_specific_async_data(self):
        self.capture("$aldff", ALOAD=[7], AD=[6, 5])
        for lane, active, inactive in (
            (8, "retained", "removed_missing"),
            (11, "removed_missing", "retained"),
        ):
            with self.subTest(q=lane):
                self.net["netnames"]["capture"]["bits"] = [lane]
                got = self.run_check()
                for group in (active, inactive, "removed_partial"):
                    self.assertEqual(got["pairs"][group], {"absent": 1})
                extra = got["async_on_d_en_absent"]
                self.assertEqual(extra["details"][active], {"candidate/exact/AD": 1})
                self.assertEqual(extra["details"][inactive], {"absent/exact": 1})
                self.assertEqual(extra["details"]["removed_partial"], {"candidate/exact/ALOAD": 1})
                self.assertEqual(extra["pairs"][active + "_cross_domain"], {"candidate": 1})
                self.assertEqual(
                    extra["examples"]["removed_partial/candidate/exact/ALOAD"], [["top.sel", "top.capture"]]
                )

    def test_set_clear_are_per_lane_and_count_a_pair_once(self):
        self.capture("$dffsr", SET=[7, 5], CLR=[6, 5])
        got = self.run_check()["async_on_d_en_absent"]
        self.assertEqual(got["details"]["retained"], {"candidate/exact/CLR": 1})
        self.assertEqual(got["details"]["removed_partial"], {"candidate/exact/SET": 1})
        self.assertEqual(got["details"]["removed_missing"], {"absent/exact": 1})
        self.net["netnames"]["capture"]["bits"] = [11]
        got = self.run_check()["async_on_d_en_absent"]
        self.assertEqual(got["details"]["removed_missing"], {"candidate/exact/SET+CLR": 1})
        self.assertEqual(got["pairs"]["removed_missing"], {"candidate": 1})
        self.assertEqual(got["pairs"]["retained"], {"absent": 1})

    def test_reset_mux_and_enable_are_separate(self):
        # The mux's other lane uses high. It cannot reach ARST through bit 9.
        self.capture("$adff", ARST=[9])
        got = self.run_check()["async_on_d_en_absent"]
        self.assertEqual(got["details"]["retained"], {"candidate/exact/ARST": 1})
        self.assertEqual(got["details"]["removed_partial"], {"candidate/exact/ARST": 1})
        self.assertEqual(got["details"]["removed_missing"], {"absent/exact": 1})
        self.capture("$adffe", ARST=[9], EN=[6])
        got = self.run_check()
        self.assertEqual(got["pairs"]["retained"], {"candidate": 1})
        self.assertNotIn("retained", got["async_on_d_en_absent"]["pairs"])

    def test_combined_pins_and_enable(self):
        for kind, pins, label in (
            ("$aldffe", {"ALOAD": [7], "AD": [7, 5]}, "ALOAD+AD"),
            ("$dffsre", {"SET": [7, 5], "CLR": [7, 5]}, "SET+CLR"),
        ):
            with self.subTest(kind=kind):
                self.setUp()
                self.capture(kind, EN=[6], **pins)
                got = self.run_check()
                self.assertEqual(got["pairs"]["retained"], {"candidate": 1})
                self.assertEqual(
                    got["async_on_d_en_absent"]["details"],
                    {
                        "removed_missing": {"absent/exact": 1},
                        "removed_partial": {f"candidate/exact/{label}": 1},
                    },
                )
                self.net["cells"]["capture"]["connections"]["EN"] = [6, 5]
                self.assertEqual(self.run_check()["details"]["retained"], {"unknown/enable": 1})

    def test_async_unknown_is_separate_from_data_absence(self):
        for ports in ({"ALOAD": [7]}, {"AD": [6], "ALOAD": [7]}, {"AD": [6, 5], "ALOAD": [7, 5]}):
            with self.subTest(ports=ports):
                self.setUp()
                self.capture("$aldff", **ports)
                got = self.run_check()
                self.assertEqual(got["pairs"]["retained"], {"absent": 1})
                self.assertEqual(got["async_on_d_en_absent"]["pairs"]["retained"], {"unknown": 1})
        self.setUp()
        self.capture("$adff", ARST=[9])
        self.net["cells"]["mux"]["type"] = "$opaque"
        self.assertEqual(self.run_check()["async_on_d_en_absent"]["pairs"]["retained"], {"unknown": 1})
        self.net["cells"]["capture"]["port_directions"]["ARST"] = "inout"
        self.net["cells"]["mux"]["type"] = "$mux"
        self.assertEqual(self.run_check()["async_on_d_en_absent"]["pairs"]["retained"], {"unknown": 1})

    def test_direction_and_absent_report_node(self):
        self.after["edges"].append([3, 1, 2, 1])
        self.assertEqual(self.run_check()["pairs"]["added"], {"absent": 1})
        self.after["nodes"].pop(2)
        self.after["edges"] = [[1, 2, 2, 1]]
        self.assertEqual(self.run_check()["pairs"]["removed_partial"], {"candidate": 1})

    def test_mismatch_does_not_count_as_absence(self):
        for field, value in (("clock", "top.b"), ("width", 2), ("line", 99), ("edge", "negedge")):
            with self.subTest(field=field):
                self.setUp()
                for report in (self.before, self.after):
                    report["nodes"][0][field] = value
                self.assertEqual(self.run_check()["pairs"]["removed_missing"], {"unknown": 1})

    def test_duplicates_and_metadata_changes(self):
        self.before["nodes"].append(self.before["nodes"][0])
        self.after["nodes"][1]["clock"] = "top.b"
        self.before["edges"].append([2, 3, 64])
        got = self.run_check()
        for group in ("removed_missing", "retained", "removed_duplicate"):
            self.assertEqual(got["pairs"][group], {"unknown": 1})

    def test_unknown_gate_and_multiple_drivers(self):
        self.net["cells"]["mux"]["type"] = "$opaque"
        self.assertEqual(self.run_check()["pairs"]["retained"], {"unknown": 1})
        self.net["cells"]["second"] = self.net["cells"]["mux"]
        self.assertEqual(self.run_check()["details"]["retained"], {"unknown/driver": 1})

    def test_clock_and_data_directions(self):
        for pin, value in (("Q", "input"), ("D", "output"), ("CLK", "output")):
            with self.subTest(pin=pin):
                self.setUp()
                self.net["cells"]["low"]["port_directions"][pin] = value
                self.assertEqual(self.run_check()["pairs"]["retained"], {"unknown": 1})

    def test_site_suffix_and_dangling_clock(self):
        self.net["netnames"]["low"]["attributes"]["src"] = "otherdemo.sv:2.1"
        self.assertEqual(self.run_check()["details"]["retained"], {"unknown/site": 1})
        self.setUp()
        del self.net["ports"]["a"]
        self.assertEqual(self.run_check()["details"]["retained"], {"unknown/clock": 1})

    def test_generated_scope_requires_matching_site(self):
        for report in (self.before, self.after):
            report["nodes"][1]["name"] = "top.m.gen_inner.low"
        self.net["netnames"]["m.low"] = self.net["netnames"].pop("low")
        self.assertEqual(self.run_check()["details"]["retained"], {"candidate/scope": 1})
        self.net["netnames"]["m.low"]["attributes"]["src"] = "different.sv:2.1"
        self.assertEqual(self.run_check()["details"]["retained"], {"unknown/site": 1})

    def test_unsupported_cell_never_turns_into_a_missing_edge(self):
        self.net["cells"]["mux"]["type"] = "$dlatch"
        for group in ("removed_missing", "removed_partial", "retained"):
            self.assertEqual(self.run_check()["pairs"][group], {"unknown": 1})

    def test_memory_and_overlapping_endpoints(self):
        self.net["memories"] = {"high": {}}
        self.net["netnames"]["sel"]["bits"] = [6]
        got = self.run_check()
        self.assertEqual(got["details"]["removed_missing"], {"unknown/memory": 1})
        self.assertEqual(got["details"]["retained"], {"unknown/alias": 1})

    def test_known_fields_and_generate_order(self):
        for rtl, key, suffix, count, width, offset in (
            ("flash_phy_rd_buffers.sv", "m.out_o", "out_o.data", 85, 64, 21),
            ("flash_phy_rd_buffers.sv", "m.out_o", "out_o.addr", 85, 16, 5),
            ("flash_phy_rd.sv", "m.rd_attrs", "rd_attrs.descramble", 20, 1, 3),
            ("ibex_register_file_ff.sv", "m.rf_reg_q", "g_rf_flops[2].rf_reg_q", 1209, 39, 39),
            ("ibex_id_stage.sv", "m.imd_val_q", "gen_intermediate_val_reg[0].imd_val_q", 68, 34, 34),
            ("ibex_icache.sv", "m.fill_err_q", "gen_fbs[2].gen_data_buf[1].fill_err_q", 8, 1, 5),
        ):
            node = {"name": "top.m." + suffix, "file": rtl, "width": width}
            self.assertEqual(
                oracle.part(node, key, tuple(range(count))), tuple(range(offset, offset + width))
            )
            self.assertEqual(oracle.part(node, key, tuple(range(count - 1))), ())


if __name__ == "__main__":
    unittest.main()
