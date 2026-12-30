"""Regression tests for both directions of the independent dual-write inventory."""

import json
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.dual_write import check_top, compare, labels
from bench.opentitan.masked_ram.check_top import Net
from bench.opentitan.ram_read.labels import Port


def fixture():
    graph = {"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []}
    known = {}

    def node(name, width, depth=None):
        if name not in known:
            known[name] = len(graph["nodes"])
            item = {"name": name, "width": width}
            if depth:
                item["storage_depth"] = depth
            graph["nodes"].append(item)
        return known[name]

    for (src, dst), pair in labels.inventory().items():
        if not pair.active:
            continue
        a = node(src, pair.size)
        b = node(dst, pair.width * pair.depth, pair.depth)
        lanes = []
        for i, pin in enumerate(pair.pins):
            for col in range(pair.width):
                if pin.data & (1 << col):
                    lanes.append({"source": [i, i + 1], "kind": "dependency",
                                  "dest": [col, col + (pair.depth - 1) * pair.width + 1],
                                  "repeat": {"stride": pair.width, "count": pair.depth, "aligned": True}})
            if pin.control:
                lanes.append({"source": [i, i + 1], "kind": "control", "dest": [0, pair.depth * pair.width]})
        graph["edges"].append([a, b, 0])
        graph["edge_bits"].append(len(graph["bit_maps"]))
        graph["bit_maps"].append({"count": len(lanes), "more": lanes})
    return graph


class DualWrite(unittest.TestCase):
    def test_candidate_universe_and_masks(self):
        pairs = labels.inventory()
        self.assertEqual(len(pairs), 68)
        self.assertEqual(sum(pair.active for pair in pairs.values()), 39)
        negative = [key for key, pair in pairs.items() if not pair.active]
        self.assertEqual(sum("u_usbdev" in dst for _, dst in negative), 16)
        self.assertTrue(all(dst.endswith("mem[b_addr_i]") for _, dst in negative))
        rx = next(v for (k, _), v in pairs.items() if k.endswith(".sram_wdata"))
        self.assertEqual(rx.pins[8].data, (1 << 9) | (1 << 17))
        bus = next(v for (k, d), v in pairs.items() if "reqfifo.g_storage_mux" in k and "u_usbdev" in d)
        self.assertEqual(bus.pins[21 + 3 * 105].data, 1)
        self.assertEqual(bus.pins[59].wired_address, 1)
        self.assertTrue(bus.pins[59].enable)
        self.assertFalse(bus.pins[59].address)

    def test_exact_projection(self):
        result = compare.score(fixture())
        self.assertEqual(result["pairs"], {"tp": 39, "tn": 29, "fp": 0, "fn": 0})
        self.assertEqual(result["data"]["port"]["tp"], 480)
        self.assertEqual(result["data"]["storage"]["tp"], 409600)
        self.assertTrue(compare.exact(result, strict_control=True))

    def test_missing_and_read_only_pairs(self):
        g = fixture()
        src, dst = next(k for k, v in labels.inventory().items() if k[0].endswith(".pkt_start_rd"))
        b = next(i for i, v in enumerate(g["nodes"]) if v["name"] == dst)
        g["nodes"].append({"name": src, "width": 1})
        g["edges"][0] = [len(g["nodes"]) - 1, b, 0]
        g["bit_maps"][0] = {"count": 1, "primary": {"source": [0, 1], "dest": [0, 16384], "kind": "control"}}
        result = compare.score(g)
        self.assertEqual((result["pairs"]["fp"], result["pairs"]["fn"]), (1, 1))
        self.assertFalse(compare.exact(result))

    def test_first_row_is_not_the_whole_ram(self):
        g = fixture()
        lane = next(x for m in g["bit_maps"] for x in m["more"] if "repeat" in x)
        depth = lane.pop("repeat")["count"]
        lane["dest"][1] = lane["dest"][0] + 1
        result = compare.score(g)
        self.assertEqual(result["data"]["storage"]["fn"], depth - 1)
        self.assertEqual(result["data"]["port"]["fn"], 0)
        self.assertFalse(compare.exact(result))

    def test_partial_and_control_precision_are_explicit(self):
        g = fixture()
        a = next(i for i, n in enumerate(g["nodes"]) if n["name"].endswith(".sram_wdata"))
        edge = next(i for i, e in enumerate(g["edges"]) if e[0] == a)
        g["edges"][edge][2] = 64
        m = g["bit_maps"][g["edge_bits"][edge]]
        m["more"].append({"source": [0, 1], "dest": [0, 1], "kind": "control"})
        m["count"] += 1
        result = compare.score(g)
        self.assertTrue(compare.exact(result))
        self.assertFalse(compare.exact(result, require_complete=True))
        self.assertFalse(compare.exact(result, strict_control=True))

    def test_legacy_dimensions_and_contradictory_geometry(self):
        g = fixture()
        node = next(n for n in g["nodes"] if "storage_depth" in n)
        depth = node.pop("storage_depth")
        node["dimensions"] = [[0, depth - 1]]
        self.assertTrue(compare.exact(compare.score(g)))
        node["storage_depth"] = depth
        node["dimensions"][0][1] -= 1
        with self.assertRaises(ValueError):
            compare.score(g)

    def test_empty_graph_and_bad_geometry(self):
        g = fixture()
        for k in ("edges", "edge_bits", "bit_maps"):
            g[k] = []
        self.assertEqual(compare.score(g)["pairs"]["fn"], 39)
        g["nodes"][0]["width"] += 1
        with self.assertRaises(ValueError):
            compare.score(g)

    def test_unlisted_input_and_duplicate_edge(self):
        g = fixture()
        g["nodes"].append({"name": "unexpected", "width": 1})
        g["edges"].append([len(g["nodes"]) - 1, g["edges"][0][1], 0])
        g["edge_bits"].append(None)
        result = compare.score(g)
        self.assertFalse(compare.exact(result))
        self.assertEqual(result["outside_inventory"][0]["source"], "unexpected")
        g["edges"][-1] = g["edges"][0]
        with self.assertRaises(ValueError):
            compare.score(g)

    def test_every_pin_is_in_bounds(self):
        for pair in labels.inventory().values():
            for p in pair.pins:
                self.assertLess(p.data | p.select, 1 << pair.width)
                self.assertLess(p.address | p.wired_address, pair.depth)
                self.assertFalse(p.data & p.select)

    def test_pair_universe_does_not_shrink_after_suppressing_read_inputs(self):
        g = fixture()
        perfect = compare.score(g)
        g["edges"] = []
        g["edge_bits"] = []
        none = compare.score(g)
        for field in ("pairs", "control_offsets"):
            self.assertEqual(sum(perfect[field].values()), sum(none[field].values()))
        for field in ("port", "storage"):
            self.assertEqual(sum(perfect["data"][field].values()), sum(none["data"][field].values()))

    def test_writer_order_and_unmatched_extra_port(self):
        def writer(addr, clk, data):
            return {"type": "$memwr_v2", "port_directions": {},
                    "parameters": {"MEMID": "ram.mem", "CLK_POLARITY": "1", "CLK_ENABLE": "1"},
                    "connections": {"CLK": [clk], "ADDR": [addr], "DATA": data, "EN": ["1", "1"]}}

        wires = {"a_addr_i": [1], "b_addr_i": [2], "a_wdata_i": [3, 4], "b_wdata_i": [5, 6],
                 "clk_a_i": [7], "clk_b_i": [8]}
        cells = {"b": writer(2, 8, [5, 6]), "a": writer(1, 7, [3, 4])}
        top = {"cells": cells, "netnames": {"ram." + k: {"bits": v} for k, v in wires.items()},
               "memories": {"ram.mem": {"width": 2, "size": 2, "start_offset": 0}}}
        ports = [Port("ram.", 2, 2, name) for name in ("a_", "b_")]
        check_top.bind_all(Net(top), ports)
        cells["extra"] = writer(9, 7, [3, 4])
        with self.assertRaises(ValueError):
            check_top.bind_all(Net(top), ports)
        del cells["extra"]
        cells["a"] = writer(1, 7, [4, 3])
        with self.assertRaises(ValueError):
            check_top.bind_all(Net(top), ports)

    def test_mismatched_lane_metadata_fails_closed(self):
        g = fixture()
        g["bit_maps"][0]["count"] += 1
        with self.assertRaises(ValueError):
            compare.score(g)

    def test_both_export_formats(self):
        with TemporaryDirectory() as directory:
            for suffix in ("html", "json"):
                path = Path(directory) / ("network." + suffix)
                text = json.dumps(fixture())
                if suffix == "html":
                    text = '<script id="network-data" type="application/json">' + text + "</script>"
                path.write_text(text)
                self.assertTrue(compare.exact(compare.load(path)))


if __name__ == "__main__":
    unittest.main()
