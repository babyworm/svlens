"""Exercise absence, missing evidence and range semantics without an OpenTitan checkout."""

import copy
import unittest

if __package__:
    from .score_pins import labels, measure
else:
    from score_pins import labels, measure

from bench.opentitan.pin_ranges import decode_lane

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

    def test_repeated_spans_distinguish_aligned_data_from_a_selector(self):
        for control in (False, True):
            net = graph()
            net["nodes"][2]["width"] = 16
            net["edges"][0][2] = 16 if control else 0
            lane = {"source": [0, 2], "dest": [1, 15], "kind": "control" if control else "dependency",
                    "repeat": {"stride": 4, "count": 4, "aligned": not control}}
            net["bit_maps"][0]["primary"] = lane
            pins = {(i, 4 * row + 1 + j, "control" if control else "data")
                    for row in range(4) for i in range(2) for j in range(2) if control or i == j}
            expected = {("s", "q"): pins}
            result = measure(net, {"s": 2, "q": 16}, expected, roles=True)
            self.assertEqual(result["counts"], {"tp": len(pins), "fp": 0, "fn": 0, "tn": 64 - len(pins)})
            for malformed in ({"stride": 5}, {"stride": 3}, {"count": False}, {"aligned": 1}):
                bad = copy.deepcopy(net)
                bad["bit_maps"][0]["primary"]["repeat"].update(malformed)
                with self.assertRaises(ValueError):
                    measure(bad, {"s": 2, "q": 16}, expected, roles=True)

    def test_read_and_write_columns_repeat_independently(self):
        for aligned in (True, False):
            for writes in (1, 4):
                lane = {"source": [2, 14], "dest": [1, 3 + (writes - 1) * 4],
                        "kind": "dependency" if aligned else "control",
                        "source_repeat": {"stride": 5, "count": 3, "aligned": aligned}}
                if writes > 1:
                    lane["repeat"] = {"stride": 4, "count": writes, "aligned": aligned}
                expected = [(5 * r + 2 + i, 4 * w + 1 + j) for r in range(3) for w in range(writes)
                            for i in range(2) for j in range(2) if not aligned or i == j]
                decoded = decode_lane(lane, 15, 16)
                self.assertCountEqual(decoded.pairs(), expected)
                actual = [(i, j) for lo, hi, bits in decoded.bitsets() for i in range(lo, hi)
                          for j in range(16) if bits >> j & 1]
                self.assertCountEqual(actual, expected)
                for invalid in (None, {"stride": 3}, {"count": 4}, {"aligned": 1}, {"stride": True},
                                {"count": False}, {"aligned": not aligned} if writes > 1 else {"count": 0}):
                    bad = copy.deepcopy(lane)
                    if invalid is None:
                        bad["source_repeat"] = None
                    else:
                        bad["source_repeat"].update(invalid)
                    with self.assertRaises(ValueError):
                        decode_lane(bad, 15, 16)

    def test_bitsets_do_not_fill_holes_between_words(self):
        for stride in (3, 5, 9):
            for count in (2, 7, 257):
                for aligned in (True, False):
                    lane = {"source": [1, 3], "dest": [1, (count - 1) * stride + 3], "kind": "dependency",
                            "repeat": {"stride": stride, "count": count, "aligned": aligned}}
                    decoded = decode_lane(lane, 3, stride * count)
                    actual = [(i, j) for lo, hi, mask in decoded.bitsets() for i in range(lo, hi)
                              for j in range(stride * count) if (mask >> j) & 1]
                    self.assertCountEqual(actual, decoded.pairs())

    def test_reference_populations_are_independent_of_graph_coverage(self):
        populations = {
            name: (len(pins), sum(map(len, pins.values())), sum(w[a] * w[b] for a, b in pins) * (2 if roles else 1))
            for name, w, pins, roles in labels()
        }
        self.assertEqual(populations, {
            "i2c_index": (24, 855, 1050), "word_index": (11, 6528, 27136), "csr_snapshot": (8, 532, 2304),
            "spi_filter": (256, 256, 1024),
        })

    def test_exact_roles_count_data_and_control_on_the_same_pins(self):
        net = graph()
        net["edges"][0][2] = 32
        item = net["bit_maps"][0]
        item.update(count=2, alternate=dict(item["primary"], kind="aligned"))
        del item["alternate"]["aligned"]
        truth = {key: {(i, j, role) for i, j in pins for role in ("data", "control")}
                 for key, pins in TRUTH.items()}
        self.assertEqual(measure(net, WIDTHS, truth, roles=True)["counts"],
                         {"tp": 4, "fn": 0, "fp": 0, "tn": 8})
        net["edges"][0][2] = 16
        with self.assertRaises(ValueError):
            measure(net, WIDTHS, truth, roles=True)
        item.update(count=1)
        del item["alternate"]
        result = measure(net, WIDTHS, truth, roles=True)
        self.assertEqual(result["counts"], {"tp": 2, "fn": 2, "fp": 0, "tn": 8})
        self.assertEqual(result["differences"][0]["missing"], [(0, 0, "data"), (1, 1, "data")])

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
