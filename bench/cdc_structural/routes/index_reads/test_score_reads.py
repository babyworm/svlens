"""Exercise reference and coverage checks without synthesis tools or an svlens binary."""

import csv
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.repeat.compare import Network
from bench.cdc_structural.routes.index_reads import score_reads as score
from bench.cdc_structural.routes.index_reads import sweep


def network(*, partial=False, missing=False, wrong=False, flag=None):
    step: dict = {"name": "top.q"}
    if flag is not None:
        step["indexed_read"] = {"review_arithmetic": flag}
    data = {
        "nodes": [{"name": "top.q", "width": 2}, {"name": "top.payload", "width": 3}],
        "edges": [[1, 0, (64 if partial else 0) | (16 if wrong else 0), 1]],
        "steps": [step, dict(step, control=True)],
        "edge_bits": [0],
        "bit_maps": [{"count": 1, "primary": {
            "source": [1, 2], "dest": [0, 1], "kind": "control" if wrong else "aligned",
        }}],
        "path_limited": False,
    }
    if not missing:
        data["nodes"].append({"name": "top.addr", "width": 2})
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "net.json"
        path.write_text(json.dumps(data))
        return Network(path)


def result(rows=(), **options):
    truth = {"payload": {(1, 0, "data")}, "addr": {(1, 0, "control")}}
    refs = dict.fromkeys(score.VIEWS, truth)
    return score.compare(rows, network(**options), {"payload": 3, "addr": 2}, 2, refs)


class ReadScore(unittest.TestCase):
    def test_missing_path_with_known_registers_is_an_ordinary_miss(self):
        counts, review, gaps = result()
        self.assertEqual((review, gaps), ("absent", {}))
        self.assertEqual(counts["settled"]["pins"]["fn"], 1)
        self.assertEqual(counts["settled"]["alerts"]["fn"], 2)

    def test_a_missing_register_or_partial_route_never_earns_negative_credit(self):
        for kwargs, unknown in (({"missing": True}, 4), ({"partial": True}, 6)):
            counts, review, gaps = result(**kwargs)
            self.assertEqual(review, "incomplete")
            self.assertTrue(gaps)
            self.assertEqual(counts["native"]["pins"]["unsupported"], unknown)
            self.assertEqual(counts["native"]["pins"]["unsupported_active"], 1)

    def test_setup_notices_cannot_score_quiet_negatives(self):
        rows = [{"source": "top.q", "dest": "", "rule": "Setup_trace", "category": "INFO"}]
        counts, review, gaps = result(rows)
        self.assertEqual(review, "incomplete")
        self.assertEqual(set(gaps), {"addr", "payload"})
        self.assertEqual(counts["slang"]["pins"]["unsupported"], 10)

    def test_malformed_projection_is_rejected(self):
        hit = {"flags": 0, "lanes": [{"source": [1, 4], "dest": [0, 1], "kind": "aligned"}]}
        for width in (3, 4):
            with self.assertRaises(ValueError):
                score.routes(hit, width, 2)

    def test_pin_presence_and_role_discrepancies_are_independent(self):
        counts, _, _ = result(wrong=True)
        self.assertEqual(counts["slang"]["pins"]["tp"], 1)
        self.assertEqual(counts["slang"]["data"]["fn"], 1)
        self.assertEqual(counts["slang"]["control"]["fp"], 1)

    def test_metadata_does_not_change_alert_scores(self):
        for flag, expected in ((True, "reviewed"), (False, "unreviewed"), (None, "absent")):
            counts, review, _ = result(flag=flag)
            self.assertEqual(review, expected)
            self.assertEqual(counts["settled"]["alerts"]["tp"], 0)
        with self.assertRaises(ValueError):
            result(flag=1)

    def test_reference_populations_are_independent_of_graph_evidence(self):
        for split in (False, True):
            cases = list(score.fixtures(split=split))
            self.assertEqual(len(cases), 36)
            self.assertEqual(sum(sum(widths.values()) * w for _, _, widths, w, _ in cases), 827)
            self.assertEqual(sum(ref["slang"] != ref["native"] for *_, ref in cases), 9)

    def test_sweep_keeps_each_independent_mapping_and_absent_pin(self):
        rows = list(score.fixtures(Path(__file__).with_name("sweep.csv")))
        self.assertEqual(len(rows), 272)
        self.assertEqual(len({name for name, *_ in rows}), len(rows))
        self.assertEqual(sum(ref["slang"] != ref["native"] for *_, ref in rows), 114)
        for view, expected in (("settled", 1532), ("slang", 1532), ("native", 2306)):
            self.assertEqual(sum(len(ref[view]["payload"]) for *_, ref in rows), expected)
            self.assertEqual(sum(len(ref[view]["addr"]) for *_, ref in rows), 766)

    def test_invalid_or_truncated_reference_fails_before_analysis(self):
        rows = list(sweep.candidates())
        self.assertEqual(len(rows), 272)
        self.assertEqual(sum((n+2)*w for _, n, w, _ in rows), 6282)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "partial.csv"
            with path.open("w", newline="") as out:
                writer = csv.DictWriter(out, fieldnames=sweep.FIELDS)
                writer.writeheader()
                writer.writerow(rows[0][0])
            with self.assertRaises(ValueError):
                list(sweep.reference(path))


if __name__ == "__main__":
    unittest.main()
