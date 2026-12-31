"""Exercise the fixed population and errors that a port-only comparison misses."""

import json
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.masked_ram.check_top import Net, data_inputs, verify_address
from bench.opentitan.masked_ram.compare import (
    Observed,
    changes,
    exact,
    load,
    read,
    score,
)
from bench.opentitan.masked_ram.labels import CFG, DMEM, inventory


def graph(entries, flags=0):
    pair, item = next((p, v) for p, v in inventory().items() if v.ram == CFG)
    return {
        "nodes": [{"name": pair[0], "width": len(item.lanes)},
                  {"name": pair[1], "width": 672, "storage_depth": 21}],
        "edges": [[0, 1, flags]],
        "edge_bits": [0],
        "bit_maps": [{"primary": entries[0], "more": entries[1:], "count": len(entries)}],
    }


def perfect():
    return {p: Observed("full", [item.ram.expand(m) for m in item.lanes], [0] * len(item.lanes))
            for p, item in inventory().items()}


class TestMaskedRam(unittest.TestCase):
    def test_population(self):
        pairs = inventory()
        self.assertEqual(len(pairs), 98)
        self.assertEqual(sum(v.ram == DMEM for v in pairs.values()), 97)
        upper = next(v for (s, _), v in pairs.items() if s.endswith("rf[0][311:156]"))
        self.assertEqual(upper.lanes[0], 1 << 156)
        self.assertEqual(upper.lanes[-1], 1 << 311)
        for item in pairs.values():
            if item.group.startswith("request"):
                self.assertEqual(item.lanes[:106], item.lanes[106:])
                self.assertEqual([i for i, v in enumerate(item.lanes[:106]) if v], list(range(22, 54)))
                self.assertEqual(item.lanes[22].bit_count(), 32 if item.ram == DMEM else 1)

    def test_missing_edges_stay_in_denominator(self):
        result = score(read({"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []}))
        self.assertEqual(result["status"], {"missing": 98})
        self.assertEqual(result["port"]["fn"], 24264)
        self.assertEqual(result["storage"]["fn"], 3098944)
        self.assertFalse(exact(result))

    def test_missing_last_row_survives_port_union(self):
        seen = perfect()
        key = next(p for p, item in inventory().items() if item.ram == CFG)
        seen[key].data[22] ^= 1 << (20 * 32)
        result = score(seen)
        self.assertEqual(result["port"]["fn"], 0)
        self.assertEqual(result["storage"]["fn"], 1)
        self.assertEqual(result["issues"][0]["missing"]["row"], 20)
        self.assertFalse(exact(result))
        self.assertEqual(changes(seen, perfect())["added"]["storage"]["tp"], 1)

    def test_exact_data_can_still_be_partial(self):
        seen = perfect()
        k = next(iter(seen))
        seen[k] = seen[k]._replace(status="partial")
        result = score(seen)
        self.assertTrue(exact(result))
        self.assertFalse(exact(result, require_complete=True))
        self.assertEqual(result["port"]["tn"], 3638224)
        self.assertEqual(result["storage"]["tn"], 464973632)

    def test_data_and_control_stay_separate(self):
        g = graph([{"kind": "aligned", "source": [22, 24], "dest": [0, 2]},
                   {"kind": "control", "source": [23, 24], "dest": [2, 672]}], 64)
        edge = next(o for o in read(g).values() if o.status == "partial")
        self.assertEqual(edge.data[22:24], [1, 2])
        self.assertEqual(edge.control[23].bit_count(), 670)
        g["edges"] *= 2
        g["edge_bits"] *= 2
        with self.assertRaises(ValueError):
            read(g)

    def test_invalid_bit_ranges_fail_closed(self):
        for kind, src, dst in (("aligned", [0, 2], [1, 2]), ("dependency", [0, 213], [0, 1]),
                               ("broadcast", [0, 1], [0, 673]), ("other", [0, 1], [0, 1])):
            with self.assertRaises(ValueError):
                read(graph([{"kind": kind, "source": src, "dest": dst}]))

    def test_graph_formats_and_false_cross_product(self):
        g = graph([{"kind": "dependency", "source": [22, 54], "dest": [0, 672]}])
        with TemporaryDirectory() as tmp:
            for suffix in ("json", "html"):
                path = Path(tmp) / f"graph.{suffix}"
                text = json.dumps(g)
                if suffix == "html":
                    text = f'<script id="network-data" type="application/json">{text}</script>'
                path.write_text(text)
                result = score(load(path))
                self.assertEqual(result["port"]["fp"], 32 * 31)
                self.assertEqual(result["storage"]["fp"], 32 * 31 * 21)
        g["edge_bits"][0] = None
        self.assertEqual(score(read(g))["status"], {"missing": 97, "unmapped": 1})

    def test_registers_bind_by_writer_name(self):
        pairs = {k: v for k, v in inventory().items() if k[0].endswith(("rf[0][155:0]", "rf[31][155:0]"))}
        top = {"cells": {}, "netnames": {}}
        for i, item in enumerate(reversed(pairs.values())):
            top["netnames"][item.clock] = {"bits": [2]}
            top["cells"]["$driver$" + item.writers[0]] = {
                "type": "$dff", "parameters": {"CLK_POLARITY": "1"},
                "port_directions": {"Q": "output", "CLK": "input"},
                "connections": {"CLK": [2], "Q": list(range(10 + i * 156, 166 + i * 156))},
            }
        leaves = Net(top).leaves(pairs)
        first, last = pairs
        self.assertEqual(leaves[10], {(last, 0)})
        self.assertEqual(leaves[166], {(first, 0)})
        top["cells"].popitem()
        with self.assertRaises(KeyError):
            Net(top).leaves(pairs)

    def test_mux_select_never_counts_as_payload(self):
        pins = {"A": [11, 12, 13, 14], "Y": [17, 18], "S": [15]}
        self.assertEqual(list(data_inputs("$bmux", pins, 1)), [12, 14])
        pins["A"], pins["Y"] = pins["Y"], pins["A"]
        self.assertEqual(list(data_inputs("$demux", pins, 3)), [18])
        with self.assertRaises(ValueError):
            data_inputs("$unknown", pins, 0)

    def test_swapped_or_constant_address_rejected(self):
        addr = list(range(7))
        verify_address(addr, addr, 128)
        with self.assertRaises(ValueError):
            verify_address(addr[::-1], addr, 128)
        with self.assertRaises(ValueError):
            verify_address(["0"] * 5, ["0"] * 5, 21)


if __name__ == "__main__":
    unittest.main()
