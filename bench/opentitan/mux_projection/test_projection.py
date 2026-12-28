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
