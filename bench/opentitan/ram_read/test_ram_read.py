"""Direct RAM read coverage with fixed source offsets and repeated rows."""

import json
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.masked_ram.check_top import Net
from bench.opentitan.ram_read import check_top, compare, labels


def fixture(coarse=False):
    graph = {"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []}
    names = {}

    def node(name, width, depth=None):
        if name not in names:
            names[name] = len(names)
            item = {"name": name, "width": width}
            if depth:
                item["dimensions"] = [[0, depth - 1]]
                if name.endswith(".mem"):
                    item["storage_depth"] = depth
            graph["nodes"].append(item)
        return names[name]

    for (src, dst), port in labels.inventory().items():
        size = port.width * port.depth
        lane = {"kind": "dependency", "source": [0, size], "dest": [0, port.width]}
        if not coarse:
            lane["source_repeat"] = {"count": port.depth, "stride": port.width, "aligned": True}
        graph["edges"].append([node(src, size, port.depth), node(dst, port.width), 0])
        graph["edge_bits"].append(len(graph["bit_maps"]))
        graph["bit_maps"].append({"count": 1, "primary": lane})
    return graph


class RamRead(unittest.TestCase):
    def test_dual_port_binding_uses_the_actual_address(self):
        port = labels.Port("ram.", 2, 4, "b_")

        def reader(addr, data):
            return {"type": "$memrd_v2", "port_directions": {"DATA": "output"},
                    "parameters": {"MEMID": "ram.mem", "CLK_ENABLE": "0"},
                    "connections": {"ADDR": addr, "DATA": data, "EN": ["1"]}}

        b, a = reader([3, 4], [7, 8]), reader([1, 2], [5, 6])
        net = Net({"cells": {"first": b, "second": a},
                   "memories": {"ram.mem": {"width": 2, "size": 4, "start_offset": 0}},
                   "netnames": {"ram.b_addr_i": {"bits": [3, 4]}}})
        self.assertEqual(check_top.bind_reader(net, port)["DATA"], [7, 8])
        b["connections"]["ADDR"] = [4, 3]
        with self.assertRaises(ValueError):
            check_top.bind_reader(net, port)
        a["connections"]["ADDR"] = b["connections"]["ADDR"] = [3, 4]
        with self.assertRaises(ValueError):
            check_top.bind_reader(net, port)

    def test_fixed_population_and_physical_ports(self):
        pairs = labels.inventory()
        self.assertEqual(len(pairs), 28)
        self.assertEqual(len(set(pairs.values())), 24)
        self.assertEqual(len({p.scope for p in pairs.values()}), 22)
        self.assertEqual(sum((p.depth - 1).bit_length() for p in set(pairs.values())), 291)
        r = compare.score(fixture())
        self.assertTrue(compare.exact(r, True))
        self.assertEqual(r["port"]["tp"], 1019)
        self.assertEqual(r["storage"]["tp"], 12722176)
        self.assertEqual(r["physical"]["port"]["tp"], 883)
        self.assertEqual(r["physical"]["storage"]["tp"], 12615680)

    def test_coarse_dependencies(self):
        r = compare.score(fixture(True))
        self.assertFalse(compare.exact(r))
        self.assertEqual(r["port"]["fp"], 47228)
        self.assertEqual(r["storage"]["fp"], 669005824)
        self.assertEqual(r["physical"]["port"]["fp"], 42724)
        self.assertEqual(r["physical"]["storage"]["fp"], 665409536)

    def test_missing_writer_visible_when_other_port_is_present(self):
        g = fixture()
        i = next(i for i, (s, _) in enumerate(labels.inventory()) if s.endswith("mem[b_addr_i]"))
        del g["edges"][i]
        del g["edge_bits"][i]
        r = compare.score(g)
        self.assertEqual(r["status"]["missing"], 1)
        self.assertGreater(r["port"]["fn"], 0)
        self.assertEqual(r["physical"]["port"]["fn"], 0)
        self.assertFalse(compare.exact(r))

    def test_no_graph_still_has_all_negatives_and_positives(self):
        r = compare.score({"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []})
        self.assertEqual(r["status"], {"missing": 28})
        self.assertEqual(r["port"], {"tp": 0, "fp": 0, "fn": 1019, "tn": 47228})
        self.assertEqual(r["physical"]["storage"]["fn"], 12615680)

    def test_overlapping_repeats_keep_offset_order(self):
        g = fixture()
        m = g["bit_maps"][0]
        first = m["primary"]
        w, dep = first["source_repeat"]["stride"], first["source_repeat"]["count"]
        first["source_repeat"]["count"] = 5
        first["source"][1] = 5 * w
        last = {"source": [4 * w, dep * w], "dest": [0, w], "kind": "dependency",
                "source_repeat": {"count": dep - 4, "stride": w, "aligned": True}}
        m.update(count=2, alternate=last)
        self.assertTrue(compare.exact(compare.score(g)))
        last["source"][1] -= w
        last["source_repeat"]["count"] -= 1
        r = compare.score(g)
        self.assertEqual(r["port"]["fn"], 0)
        self.assertEqual(r["storage"]["fn"], w)
        self.assertEqual(r["issues"][0]["missing"]["row"], dep - 1)
        self.assertFalse(compare.exact(r))

    def test_control_evidence_cannot_replace_data(self):
        g = fixture()
        g["bit_maps"][0]["primary"]["kind"] = "control"
        r = compare.score(g)
        self.assertGreater(r["port"]["fn"], 0)
        self.assertFalse(compare.exact(r))

    def test_extra_pin_keeps_source_and_dest_distinct(self):
        g = fixture()
        m = g["bit_maps"][0]
        m.update(count=2, alternate={"source": [3, 4], "dest": [5, 6], "kind": "aligned"})
        r = compare.score(g)
        self.assertEqual(r["storage"]["fp"], 1)
        self.assertEqual(r["issues"][0]["extra"], {"column": 3, "row": 0, "capture_offset": 5})

    def test_bad_repetition_and_duplicate_pairs_fail(self):
        for field in ({"stride": 0}, {"count": 0}, {"aligned": 1}):
            g = fixture()
            g["bit_maps"][0]["primary"]["source_repeat"].update(field)
            with self.assertRaises(ValueError):
                compare.score(g)
        g = fixture()
        g["edges"].append(g["edges"][0])
        g["edge_bits"].append(0)
        with self.assertRaises(ValueError):
            compare.score(g)

    def test_status_and_both_network_formats(self):
        g = fixture()
        g["edges"][0][2] = 64
        with TemporaryDirectory() as folder:
            for ext in ("html", "json"):
                data = json.dumps(g)
                if ext == "html":
                    data = f'<script id="network-data" type="application/json">{data}</script>'
                path = Path(folder) / f"network.{ext}"
                path.write_text(data)
                r = compare.load(path)
                self.assertTrue(compare.exact(r))
                self.assertFalse(compare.exact(r, True))


if __name__ == "__main__":
    unittest.main()
