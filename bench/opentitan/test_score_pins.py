"""Exercise absence, missing evidence and range semantics without an OpenTitan checkout."""

import copy
import unittest

if __package__:
    from .score_pins import labels, measure
else:
    from score_pins import labels, measure

WIDTHS = {"s": 2, "t": 1, "q": 2}
TRUTH = {("s", "q"): {(0, 0), (1, 1)}, ("t", "q"): set()}


def graph():
    return {
        "nodes": [{"name": k, "width": n} for k, n in WIDTHS.items()],
        "edges": [[0, 2, 16]],
        "edge_bits": [0],
        "bit_maps": [{"count": 1, "primary": {
            "source": [0, 2], "dest": [0, 2], "kind": "control", "aligned": True,
        }}],
    }


class Measure(unittest.TestCase):
    def run_graph(self, net):
        return measure(net, WIDTHS, TRUTH)

    def test_reference_populations_are_independent_of_graph_coverage(self):
        populations = {
            name: (len(pins), sum(map(len, pins.values())), sum(w[a] * w[b] for a, b in pins))
            for name, w, pins in labels()
        }
        self.assertEqual(populations, {"i2c_index": (24, 855, 1050), "word_index": (11, 6528, 27136)})

    def test_omissions_do_not_leave_the_denominator(self):
        self.assertEqual(self.run_graph(graph())["counts"], {"tp": 2, "fn": 0, "fp": 0, "tn": 4})
        self.assertEqual(self.run_graph(dict(graph(), edges=[], edge_bits=[]))["counts"],
                         {"tp": 0, "fn": 2, "fp": 0, "tn": 4})

    def test_control_ranges_count_each_pair_once(self):
        net = graph()
        item = net["bit_maps"][0]
        lane = item["primary"]
        del lane["aligned"]
        item.update(count=3, alternate=copy.deepcopy(lane), more=[copy.deepcopy(lane)])
        result = self.run_graph(net)
        self.assertEqual(result["counts"], {"tp": 2, "fn": 0, "fp": 2, "tn": 2})
        self.assertEqual(len(result["differences"]), 1)
        self.assertEqual(result["differences"][0]["extra"], [(0, 1), (1, 0)])

    def test_incomplete_evidence_cannot_score_as_a_correct_negative(self):
        for change in (
            lambda g: g["edges"][0].__setitem__(2, 80),
            lambda g: g["nodes"][2].update(trace_issues=[{"kind": "feedback"}]),
            lambda g: g["nodes"].pop(1),
            lambda g: g["nodes"].append(g["nodes"][0]),
            lambda g: g["nodes"][0].update(width=1),
            lambda g: g["nodes"][1].update(width=True),
            lambda g: g["edges"][0].__setitem__(0, False),
            lambda g: g["edges"][0].__setitem__(2, 16.0),
            lambda g: (g["edges"].append(g["edges"][0]), g["edge_bits"].append(0)),
            lambda g: g["edge_bits"].pop(),
            lambda g: g["edge_bits"].__setitem__(0, None),
            lambda g: g["bit_maps"][0].update(count=2),
            lambda g: g["bit_maps"][0].update(count=True),
            lambda g: g["bit_maps"][0]["primary"].update(source=[-1, 0]),
            lambda g: g["bit_maps"][0]["primary"].update(dest=[0, 3]),
            lambda g: g["bit_maps"][0]["primary"].update(kind="dependency"),
        ):
            net = graph()
            change(net)
            with self.subTest(mutation=change), self.assertRaises(ValueError):
                self.run_graph(net)


if __name__ == "__main__":
    unittest.main()
