"""Mutate the exported FF graph without invoking svlens."""

import copy
import json
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import compare
else:
    import compare


def graph():
    return {
        "nodes": [
            {"name": "tx", "clock": "fast", "line": 4, "file": "top.sv"},
            {"name": "rx", "clock": "slow", "line": 9, "file": "top.sv"},
        ],
        "steps": [
            {"name": "tap", "op": "&", "line": 6},
            {"name": "mux", "op": "?:", "control": True, "line": 7},
            {"name": "rx", "op": "", "line": 9},
            {"name": "other", "op": "|", "line": 8},
        ],
        # primary (tap + mux) + rx, alternate other + rx
        "joins": [1, 2, -1, 3],
        "edges": [[0, 1, 32, -2, -1, 4], [1, 0, 64]],
        "bit_maps": [
            {"count": 2, "primary": {"kind": "control", "dest": [0, 1]}},
            {"count": 1, "primary": {"kind": "aligned", "dest": [1, 2]}},
        ],
        "edge_bits": [0, None],
        "path_limited": False,
    }


class Repeat(unittest.TestCase):
    def compare(self, left, right):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp, "a.html"), Path(tmp, "b.html")
            for path, net in ((a, left), (b, right)):
                path.write_text(
                    '<html><script id="network-data" type="application/json">'
                    + json.dumps(net, indent=2)
                    + "</script></html>"
                )
            return compare.compare(a, b)

    def test_plain_json_and_embedded_graph_have_the_same_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            html, data = Path(tmp, "viewer.html"), Path(tmp, "cdc_network.json")
            net = graph()
            html.write_text('<script id="network-data" type="application/json">' + json.dumps(net) + "</script>")
            data.write_text(json.dumps(net, indent=2) + "\n")
            self.assertTrue(compare.compare(html, data)["same"])
            net["nodes"][0]["clock"] = "changed"
            data.write_text(json.dumps(net))
            self.assertEqual(compare.compare(data, html)["changes"], {"endpoints": 2})

    def test_extra_steps_follow_their_edge_in_bit_mapping_order(self):
        left = graph()
        left["bit_maps"][0].update(count=4, alternate={"kind": "aligned"},
                                   more=[{"dest": [1, 2]}, {"dest": [2, 3]}])
        left["more_paths"] = {"0": -2}
        right = copy.deepcopy(left)
        right["joins"].extend([2, 3, 1, -3])
        right["more_paths"] = {"0": [-2, -4]}
        self.assertTrue(self.compare(left, right)["same"])
        right["edges"].reverse()
        right["edge_bits"].reverse()
        right["more_paths"] = {"1": [-4, -2]}
        self.assertTrue(self.compare(left, right)["same"])
        for refs in ({"1": [-2, 0]}, {"1": [-2, 3]}, {}):
            with self.subTest(refs=refs):
                right["more_paths"] = refs
                self.assertEqual(self.compare(left, right)["changes"], {"more_paths": 1})
        left.pop("more_paths")
        right["more_paths"] = {"1": [0, 0]}
        self.assertTrue(self.compare(left, right)["same"])
        for refs in ({"1": [-2]}, {"1": 99}, {"0": 1}, {"2": 1}, {"1": True}, {"1": [1, False]}):
            with self.subTest(refs=refs), self.assertRaises(ValueError):
                right["more_paths"] = refs
                self.compare(left, right)

    def test_ids_order_and_join_shape_are_incidental(self):
        left, right = graph(), graph()
        for key in ("nodes", "steps", "edge_bits", "bit_maps"):
            right[key].reverse()
        # tap + (mux + rx), replacing the whole path with other + rx.
        right["joins"] = [3, 2, 1, 2, 4, -1]
        right["edges"] = [[0, 1, 64], [1, 0, 32, -3, -3, -2]]
        right["edge_bits"][1] = 1
        result = self.compare(left, right)
        self.assertTrue(result["same"])
        self.assertEqual(result["left"]["with_route"], 1)
        self.assertEqual(result["left"]["without_route"], 1)

    def test_route_coverage_checks_primary_paths_independently_of_pin_completeness(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "cdc_network.json")
            data = graph()

            def assess():
                path.write_text(json.dumps(data))
                return compare.coverage(path)

            data["edges"].append([1, 0, 0])
            data["edge_bits"].append(None)
            score = assess()
            self.assertEqual(score["routes"], {"full": 1, "partial": 0, "missing": 1, "untraced": 1})
            self.assertFalse(score["passed"])
            self.assertEqual(len(score["examples"]), 2)
            self.assertEqual(score["examples"][0], {"source": "rx", "dest": "tx", "status": "untraced"})

            data["edges"][1].append(1)
            data["edges"][2].append(1)
            score = assess()
            self.assertTrue(score["passed"])
            self.assertEqual(score["routes"], {"full": 2, "partial": 1, "missing": 0, "untraced": 0})
            data["path_limited"] = True
            self.assertFalse(assess()["passed"])
            del data["path_limited"]
            self.assertFalse(assess()["passed"])

    def test_route_coverage_rejects_broken_references(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "cdc_network.json")
            for bad in (5, -3):
                net = graph()
                net["edges"][1].append(bad)
                path.write_text(json.dumps(net))
                with self.assertRaises(ValueError):
                    compare.coverage(path)

    def test_limited_and_missing_paths_remain_visible(self):
        left, right = graph(), graph()
        right["edges"][0] = [0, 1, 32]
        right["edge_bits"][0] = None
        self.assertEqual(self.compare(left, right)["changes"]["route_lost"], 1)
        self.assertEqual(self.compare(right, left)["changes"]["route_gained"], 1)
        right["path_limited"] = True
        left = copy.deepcopy(right)
        left["path_limited"] = False
        self.assertFalse(self.compare(left, right)["same"])

    def test_route_priority_is_visible(self):
        left, right = graph(), graph()
        right["joins"].extend([4, 3])
        right["edges"][0][3:] = [-3, 4, -1]
        self.assertEqual(self.compare(left, right)["changes"], {"primary": 1, "alternate": 1})

    def test_replacement_can_reuse_a_primary_fragment(self):
        left = graph()
        left["edges"][0][4:] = [1, -1]
        right = graph()
        right["joins"].extend([-1, 2])
        right["edges"][0][4:] = [-1, -3]
        self.assertTrue(self.compare(left, right)["same"])

    def test_repeated_paths_and_bit_only_alternates(self):
        left = graph()
        left["joins"][1] = 1
        left["edges"][0][4] = 1
        right = copy.deepcopy(left)
        right["edges"][0][4:] = [-1, -3]
        right["joins"].extend([4, 1])
        self.assertTrue(self.compare(left, right)["same"])
        right["joins"][-1] = 4
        self.assertEqual(self.compare(left, right)["changes"], {"alternate": 1})
        left = graph()
        left["bit_maps"][0]["alternate"] = {"kind": "aligned", "dest": [1, 2]}
        left["edges"][0] = [0, 1, 32, -2]
        right = copy.deepcopy(left)
        right["edges"][0].extend([-2, -2])
        self.assertTrue(self.compare(left, right)["same"])

    def test_missing_edge_and_multiplicity(self):
        left, right = graph(), graph()
        for key in ("edges", "edge_bits"):
            right[key].pop(0)
        self.assertEqual(self.compare(left, right)["removed"], 1)
        self.assertEqual(self.compare(right, left)["added"], 1)
        for key in ("edges", "edge_bits"):
            left[key].append(left[key][0])
        self.assertEqual(self.compare(graph(), left)["changes"]["multiplicity"], 1)

    def test_changes_in_rendered_evidence(self):
        for field, change in (
            ("flags", lambda g: g["edges"][0].__setitem__(2, 16)),
            ("primary", lambda g: g["steps"][1].update(control=False)),
            ("primary", lambda g: g["steps"][0].update(line=42)),
            ("primary", lambda g: g["joins"].__setitem__(slice(2), [2, 1])),
            ("alternate", lambda g: g["edges"][0].__setitem__(4, 1)),
            ("alternate", lambda g: g["steps"][3].update(possible=True)),
            ("bits", lambda g: g["bit_maps"][0]["primary"].update(dest=[1, 2])),
            ("endpoints", lambda g: g["nodes"][1].update(clock="div2")),
            ("endpoints", lambda g: g["nodes"][1].update(file="other.sv")),
        ):
            with self.subTest(field=field):
                right = graph()
                change(right)
                result = self.compare(graph(), right)
                self.assertFalse(result["same"])
                self.assertGreater(result["changes"][field], 0)

    def test_same_name_different_writer(self):
        left = graph()
        left["nodes"].append(dict(left["nodes"][0], line=20))
        right = copy.deepcopy(left)
        right["edges"][0][0] = 2
        self.assertEqual(self.compare(left, right)["changed"], 1)

    def test_deep_and_invalid_routes(self):
        left = graph()
        for i in range(2, 2002):
            left["joins"].extend([1, -i])
        left["edges"][0][3] = -2002
        self.assertTrue(self.compare(left, left)["same"])
        for first in (0, -1, 5):
            bad = graph()
            bad["joins"][0] = first
            with self.subTest(ref=first), self.assertRaises(ValueError):
                self.compare(graph(), bad)
        for key in ("nodes", "edge_bits", "joins"):
            bad = graph()
            bad[key].pop()
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.compare(graph(), bad)


if __name__ == "__main__":
    unittest.main()
