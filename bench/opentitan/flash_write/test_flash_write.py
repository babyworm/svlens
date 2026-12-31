"""Synthetic full-depth FLASH networks, without generating a lane per storage row."""

import json
import sys
import unittest
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.flash_write import compare, labels


def fixture(wide=False):
    graph = {"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []}
    nodes = {}

    def node(name, width, depth=None):
        if name not in nodes:
            nodes[name] = len(nodes)
            item = {"name": name, "width": width}
            if depth:
                item["storage_depth"] = depth
            graph["nodes"].append(item)
        return nodes[name]

    for (src, dst), p in labels.inventory().items():
        source = node(src, p.size)
        dest = node(dst, p.width * p.depth, p.depth)
        entries = []
        for offset in ([0, 101] if p.fifo else [0]):
            lo = offset + p.offset
            lane = {"kind": "dependency", "source": [lo, lo + p.width], "dest": [0, p.width * p.depth]}
            if not wide:
                lane["repeat"] = {"stride": p.width, "count": p.depth, "aligned": True}
            entries.append(lane)
            if p.fifo:
                start = offset + 79
                entries.append({"kind": "control", "source": [start, start + p.abits],
                                "dest": [0, p.width * p.depth]})
        graph["edges"].append([source, dest, 64 if wide else 0])
        graph["edge_bits"].append(len(graph["bit_maps"]))
        graph["bit_maps"].append({"count": len(entries), "primary": entries[0], "more": entries[1:]})
    return graph


class FlashWrite(unittest.TestCase):
    def test_all_pairs_and_declared_depth(self):
        truth = labels.inventory()
        self.assertEqual(len(truth), 32)
        self.assertEqual(len({src for src, _ in truth}), 4)
        self.assertEqual(len({dst for _, dst in truth}), 16)
        self.assertEqual(sum(p.depth == 2560 for p in truth.values()), 24)
        result = compare.score(fixture())
        self.assertTrue(compare.exact(result, True))
        self.assertEqual(result["data"]["port"], {"tp": 1824, "fp": 0, "fn": 0, "tn": 167200})
        self.assertEqual(result["data"]["storage"]["tp"], 33386496)
        self.assertEqual(result["address"]["port"], {"tp": 15808, "fp": 0, "fn": 0, "tn": 3648})
        self.assertEqual(result["address"]["storage"]["tp"], 346783744)

    def test_coarse_word_dependencies_are_false_positives(self):
        result = compare.score(fixture(wide=True))
        self.assertFalse(compare.exact(result))
        self.assertEqual(result["status"], {"partial": 32})
        self.assertEqual(result["data"]["port"]["fp"], 99936)
        self.assertEqual(result["data"]["storage"]["fp"], 1829228544)
        self.assertEqual(result["address"]["port"]["fp"], 0)

    def test_missing_pairs_remain_in_population(self):
        r = compare.score({"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []})
        self.assertEqual(r["status"], {"missing": 32})
        self.assertEqual(r["data"]["port"]["fn"], 1824)
        self.assertEqual(r["address"]["port"]["fn"], 15808)

    def test_overlapping_repeats_and_missing_last_row(self):
        graph = fixture()
        m = graph["bit_maps"][0]
        first = m["primary"]
        w = first["repeat"]["stride"]
        depth = first["repeat"]["count"]
        first["dest"][1] = w * 4
        first["repeat"]["count"] = 4
        last: dict = dict(first, dest=[w * 3, w * depth], repeat=dict(first["repeat"], count=depth - 3))
        m["more"].append(last)
        m["count"] += 1
        self.assertTrue(compare.exact(compare.score(graph)))
        last["dest"][1] -= w
        last["repeat"]["count"] -= 1
        r = compare.score(graph)
        self.assertEqual(r["data"]["storage"]["fn"], w)
        self.assertEqual(r["data"]["port"]["fn"], 0)
        self.assertEqual(r["issues"][0]["data_missing"]["row"], depth - 1)

    def test_controls_outside_fifo_address_are_not_scored(self):
        graph = fixture()
        m = next(m for m in graph["bit_maps"] if m["count"] > 1)
        m["more"].append({"kind": "control", "source": [99, 101], "dest": [0, 100]})
        m["count"] += 1
        self.assertTrue(compare.exact(compare.score(graph)))
        m["more"][0]["dest"][0] = 1
        r = compare.score(graph)
        self.assertFalse(compare.exact(r))
        self.assertEqual(r["address"]["port"]["fn"], 0)
        self.assertGreater(r["address"]["storage"]["fn"], 0)

    def test_info_truncates_the_four_high_address_bits(self):
        graph = fixture()
        info = next(m for m in graph["bit_maps"] if m["count"] > 1 and m["primary"]["repeat"]["count"] == 2560)
        info["more"][0]["source"][1] += 4
        r = compare.score(graph)
        self.assertFalse(compare.exact(r))
        self.assertEqual(r["address"]["port"]["fp"], 4 * 64)
        self.assertEqual(r["address"]["storage"]["fp"], 4 * 64 * 2560)
        self.assertEqual(r["data"]["storage"]["fp"], 0)

    def test_small_strides_match_direct_enumeration(self):
        # Include starts inside a word, cross-word slices and non-word strides.
        for width, start, stride, count in product((3, 5), range(6), range(1, 12), (1, 2, 7)):
            for span in range(1, stride + 1):
                actual = [0] * width
                for columns, rows in compare.rectangles(width, start, span, count, stride):
                    for j in range(width):
                        if columns & (1 << j):
                            actual[j] |= rows
                direct = [0] * width
                for step in range(count):
                    for i in range(span):
                        row, col = divmod(start + step * stride + i, width)
                        direct[col] |= 1 << row
                self.assertEqual(actual, direct)

    def test_disjoint_broadcasts_form_one_column(self):
        graph = fixture()
        m = graph["bit_maps"][0]
        first = m["primary"]
        first["source"][0] = 1
        first["dest"][0] = 1
        for start in (0, 64):
            m["more"].append({"source": [0, 1], "dest": [start, start + 128 * 32767 + 1],
                              "kind": "broadcast", "repeat": {"stride": 128, "count": 32768, "aligned": False}})
            m["count"] += 1
        self.assertTrue(compare.exact(compare.score(graph)))

    def test_missing_map_and_duplicate_binding(self):
        graph = fixture()
        graph["edge_bits"][0] = None
        self.assertEqual(compare.score(graph)["status"]["unmapped"], 1)
        graph["edges"].append(graph["edges"][0])
        graph["edge_bits"].append(0)
        with self.assertRaises(ValueError):
            compare.score(graph)

    def test_reject_bad_repeats_and_invalid_bounds(self):
        for err in ({"aligned": 1}, {"count": 0}, {"stride": 0}, {"count": 3}):
            graph = fixture()
            graph["bit_maps"][0]["primary"]["repeat"].update(err)
            with self.assertRaises(ValueError):
                compare.score(graph)

    def test_json_and_html(self):
        g = fixture()
        g["edges"][0][2] = 64
        with TemporaryDirectory() as tmp:
            for ext in ("html", "json"):
                path = Path(tmp) / f"network.{ext}"
                data = json.dumps(g)
                if ext == "html":
                    data = f'<script id="network-data" type="application/json">{data}</script>'
                path.write_text(data)
                r = compare.load(path)
                self.assertTrue(compare.exact(r))
                self.assertFalse(compare.exact(r, True))


if __name__ == "__main__":
    unittest.main()
