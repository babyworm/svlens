"""Small regression tests. Only the standalone checker reads the full netlist."""

import json
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from . import compare, labels
else:
    import compare
    import labels


class WritePins(unittest.TestCase):
    def test_inventory_and_impulse_masks(self):
        truth = labels.inventory()
        self.assertEqual(len(truth), 16)
        self.assertEqual(sum(m.bit_count() for masks in truth.values() for m in masks), 2048)
        for (src, _), masks in truth.items():
            base = 39 if "gen_data_buf[1]" in src else 0
            for i, mask in enumerate(masks):
                self.assertEqual(mask.bit_count(), 4)
                self.assertEqual((mask >> base) & 0xffffffff, 1 << i)
                self.assertEqual(mask >> (39 + base), 0)
                self.assertEqual(mask & ((1 << base) - 1), 0)

    def test_selector_is_never_a_payload_leaf(self):
        if __package__:
            from . import check_top
        else:
            import check_top
        mux = {"Y": [8], "A": ["0"], "B": [9], "S": [7]}
        cells = {"combine": {"type": "$reduce_xor", "connections": {"Y": [9], "A": [3, 6, "0"]}},
                 "pick": {"type": "$mux", "connections": mux}}
        for cell in cells.values():
            cell["port_directions"] = {"Y": "output"}
        cut = {"cells": cells, "ports": {k: {"bits": b} for k, b in
               (("arb", [7]), ("read0", [3, 4]), ("read1", [5, 6]), ("data0", [8]), ("data1", [4]))}}
        rows = {"read0": 0, "read1": 1}
        self.assertEqual(check_top.support(cut, rows), {(0, 0, 0, 0), (1, 1, 0, 0), (0, 1, 1, 0)})
        mux["S"] = [3]
        with self.assertRaises(ValueError):
            check_top.support(cut, rows)

    def test_missing_pairs_are_still_scored(self):
        net = {"nodes": [], "edges": [], "edge_bits": [], "bit_maps": []}
        result = compare.score(compare.read(net))
        self.assertEqual(result["port"], {"tp": 0, "fp": 0, "fn": 2048, "tn": 37888})
        self.assertEqual(result["status"], {"missing": 16})
        self.assertFalse(compare.exact(result))

    def test_individual_memory_rows_and_direction(self):
        actual = {k: ("full", [compare.all_rows(m) for m in masks])
                  for k, masks in labels.inventory().items()}
        clean = compare.score(actual)
        self.assertTrue(compare.exact(clean))
        self.assertEqual(clean["storage"]["tp"], 2048 * 256)
        prior = next(iter(actual.values()))[1]
        prior[0] ^= (1 << (123 * 78)) | (1 << (123 * 78 + 1))
        score = compare.score(actual)
        self.assertEqual((score["storage"]["fn"], score["storage"]["fp"]), (1, 1))
        self.assertEqual((score["port"]["fn"], score["port"]["fp"]), (0, 1))
        self.assertFalse(compare.exact(score))

    def test_aligned_and_control_lanes(self):
        mapping = {"count": 2, "primary": {"source": [0, 3], "dest": [5, 8], "kind": "aligned"},
                   "alternate": {"source": [0, 1], "dest": [0, 78], "kind": "control"}}
        self.assertEqual(compare.data_bits(mapping)[:4], [32, 64, 128, 0])
        mapping["primary"]["dest"] = [5, 10]
        with self.assertRaises(ValueError):
            compare.data_bits(mapping)

    def test_report_formats_and_new_cross_product(self):
        (source, dest), *_ = labels.inventory()
        matrix = {"count": 1, "primary": {"source": [0, 32], "dest": [0, 19968], "kind": "dependency"}}
        net = {"nodes": [{"name": source, "width": 32}, {"name": dest, "width": 19968}],
               "edges": [[0, 1, 0, 1]], "edge_bits": [0], "bit_maps": [matrix]}
        with TemporaryDirectory() as folder:
            for ext in ("json", "html"):
                path = Path(folder) / f"input.{ext}"
                data = json.dumps(net)
                if ext == "html":
                    data = f'<script id="network-data" type="application/json">{data}</script>'
                path.write_text(data)
                full = compare.load(path)
                self.assertEqual(compare.score(full)["port"]["fp"], 2368)
        net["edges"][0][2] = 64
        matrix["primary"]["source"] = [0, 1]
        prior = compare.read(net)
        delta = compare.changes(prior, full)
        self.assertEqual(delta["restored"], 1)
        self.assertEqual(delta["added"]["port"], {"tp": 124, "fp": 2294})
        self.assertEqual(delta["removed"]["storage"], {"tp": 0, "fp": 0})

    def test_out_of_bounds_and_duplicate_routes_are_rejected(self):
        (src, dst), *_ = labels.inventory()
        net = {"nodes": [{"name": src, "width": 32}, {"name": dst, "width": 19968}],
               "edges": [[0, 1, 0, 1]], "edge_bits": [0],
               "bit_maps": [{"count": 1, "primary": {"source": [0, 1], "dest": [0, 19969], "kind": "dependency"}}]}
        with self.assertRaises(ValueError):
            compare.read(net)
        net["bit_maps"][0]["primary"]["dest"] = [0, 1]
        net["edges"] *= 2
        net["edge_bits"] *= 2
        with self.assertRaises(ValueError):
            compare.read(net)


if __name__ == "__main__":
    unittest.main()
