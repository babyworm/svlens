"""Scorecard mutation tests without an external checkout or tool."""

import csv
import unittest
from pathlib import Path

if __package__:
    from .earlgrey_score import score, slots
else:
    from earlgrey_score import score, slots


def edge(src, dst, **fields):
    return {
        "source": src.path + ".tl_d_o[106:0]",
        "dest": dst.path + ".tl_d_i[65:0]",
        "kind": "approximate",
        **fields,
    }


POSITIONAL = {"source_bits": {"low": 106, "high": 106}, "dest_bits": {"low": 0, "high": 0}}


def selector(bit=106, offset=0):
    return {"selector_bits": [{"source_bit": bit, "dest_bits": [{"low": offset, "high": offset}]}]}


class EarlgreyArbiters(unittest.TestCase):
    def test_empty(self):
        report = score([])
        self.assertEqual((report["total"]["fn"], report["total"]["tn"]), (91, 1590))
        self.assertEqual(report["by_hosts"]["2"]["fn"], 64)
        self.assertEqual(report["by_hosts"]["3"]["fn"], 27)

    def test_independent_direct_wiring_inventory(self):
        hosts = set()
        for s in slots():
            host = f"top_earlgrey.u_xbar_main.u_sm1_{s.sm1}.gen_host_fifo[{s.host}].u_hostfifo"
            hosts.add((s.path + ".tl_d_o", host + ".tl_h_i"))
            hosts.add((host + ".tl_h_o", s.path + ".tl_d_i"))

        # A separate Yosys netlist labels the direct hops on both sides.
        with (Path(__file__).resolve().parents[1] / "array_paths/expected.csv").open(newline="") as file:
            rows = csv.DictReader(file)
            wires = set()
            for row in rows:
                if row["family"] not in ("request_host", "response_host"):
                    continue
                target = 106 if row["family"] == "request_host" else 0
                offset = target - int(row["source_low"])
                if 0 <= offset < int(row["width"]) and int(row["dest_low"]) + offset == target:
                    wires.add((row["source"], row["dest"]))
        self.assertEqual(hosts, wires)

    def test_missing_grants_and_external_feedback(self):
        ports = slots()
        rows = [
            edge(i, j, **POSITIONAL)
            for i in ports
            for j in ports
            if i.sm1 == j.sm1 and (j.sm1, j.host) != (23, 2)
        ]
        out = score(rows + [edge(ports[0], ports[1], **selector())])
        self.assertEqual([out["total"][k] for k in ("tp", "fn", "fp", "tn")], [88, 3, 1, 1589])
        self.assertEqual(len(out["missing"]), 3)
        self.assertEqual(out["by_hosts"]["2"]["fp"], 1)
        self.assertEqual(out["by_hosts"]["3"]["fn"], 3)

    def test_evidence_is_deduplicated_by_pair(self):
        a, b, c = [s for s in slots() if s.sm1 == 23]
        result = score(
            [
                edge(a, c, **POSITIONAL),
                edge(a, c, **selector()),
                edge(a, c, **selector()),
                edge(c, b),
                edge(c, c, **selector(105)),
                edge(b, b, **selector(offset=1)),
                edge(b, c, kind="direct", **POSITIONAL),
            ]
        )
        self.assertEqual([result["total"][k] for k in ("tp", "bit_specific_tp", "both_tp")], [3, 1, 1])
        self.assertEqual(len(result["other_bits"]), 2)
        self.assertEqual(len(result["direct_claims"]), 1)
        self.assertEqual(len(result["duplicates"]), 1)

    def test_unknown_selector_is_coarse(self):
        a = slots()[0]
        row = edge(a, a, selector_bits=[{"dest_bits": [{"low": 0, "high": 0}]}])
        out = score([row])["total"]
        self.assertEqual((out["tp"], out["bit_specific_tp"]), (1, 0))
        with self.assertRaises(ValueError):
            score([dict(row, **POSITIONAL)])


if __name__ == "__main__":
    unittest.main()
