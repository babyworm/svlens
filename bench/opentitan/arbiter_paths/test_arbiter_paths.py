"""Mutation tests for the six-port dependency score, without external tools."""

import unittest

from arbiter_score import grade, score


def edge(source, dest):
    def slot(n):
        return f"probe.bus[{n // 3}].port[{n % 3}].src"

    return {
        "source": slot(source) + ".tl_d_o[106:0]",
        "dest": slot(dest) + ".tl_d_i[65:0]",
        "kind": "approximate",
        "source_bits": {"low": 106, "high": 106},
        "dest_bits": {"low": 0, "high": 0},
    }


class Paths(unittest.TestCase):
    def test_full(self):
        out = score(edge(i, j) for i in range(6) for j in range(6) if i // 3 == j // 3)
        self.assertEqual([out[k] for k in ("tp", "fn", "fp", "tn", "bit_specific_tp")], [18, 0, 0, 18, 18])

    def test_incomplete(self):
        with self.assertRaises(ValueError):
            grade({"top": "probe", "summary": {"connections_analyzed": 1}, "connections": []})

    def test_empty(self):
        self.assertEqual(score([])["fn"], 18)

    def test_missing_third_grant(self):
        rows = [edge(i, j) for i in range(6) for j in range(6) if i // 3 == j // 3 and j % 3 != 2]
        out = score(rows + [rows[0]])
        self.assertEqual([out[k] for k in ("tp", "fn", "fp", "tn")], [12, 6, 0, 18])
        self.assertEqual(out["missing"], [[i, 3 * (i // 3) + 2] for i in range(6)])

    def test_selector_lanes_are_not_coarse_or_positional_edges(self):
        def selector(i, j, bit, target):
            row = edge(i, j)
            del row["source_bits"], row["dest_bits"]
            entry = {"dest_bits": [{"low": target, "high": target}]}
            if bit is not None:
                entry["source_bit"] = bit
            row["selector_bits"] = [entry]
            return row

        exact = selector(0, 2, 106, 0)
        coarse = selector(1, 2, None, 0)
        out = score([exact, edge(0, 2), coarse, selector(2, 2, 105, 0), selector(1, 1, 106, 1)])
        self.assertEqual(out["tp"], 2)
        self.assertEqual(out["bit_specific_tp"], 1)
        self.assertEqual(out["conflicting_bits"], [[1, 1], [2, 2]])
        self.assertEqual(score([exact])["bit_specific_tp"], 1)
        with self.assertRaises(ValueError):
            score([dict(exact, source_bits={"low": 106, "high": 106})])

    def test_cross_bus_and_bad_evidence(self):
        wrong = edge(2, 0)
        wrong["source_bits"] = {"low": 105, "high": 105}
        coarse = edge(2, 1)
        del coarse["dest_bits"]
        copy = dict(edge(2, 2), kind="direct")
        out = score([wrong, coarse, copy, edge(3, 0)])
        self.assertEqual(out["extra"], [[3, 0]])
        self.assertEqual(out["tp"], 2)
        self.assertEqual(out["bit_specific_tp"], 0)
        self.assertEqual(out["direct_claims"], [[2, 2]])
        self.assertEqual(out["conflicting_bits"], [[2, 0]])


if __name__ == "__main__":
    unittest.main()
