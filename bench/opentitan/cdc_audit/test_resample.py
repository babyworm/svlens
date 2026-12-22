import unittest
from collections import Counter

import audit
import resample


class Resample(unittest.TestCase):
    def test_pinned_reviews_count_the_same_path_once_per_draw(self):
        labels = audit.read_table("review-2854.tsv")
        by_draw = {k: row for row in labels for k in row["draw"].split(",")}
        self.assertEqual(len(labels), 139)
        self.assertEqual(len(by_draw), 140)
        self.assertIs(by_draw["P034"], by_draw["S39"])
        paths = [by_draw[f"P{i:03}"] for i in range(1, 101)]
        sources = [by_draw[f"S{i:02}"] for i in range(1, 41)]
        self.assertEqual(len({r["source"] for r in paths}), 69)
        self.assertEqual(len({r["source"] for r in sources}), 40)
        self.assertEqual(Counter(r["verdict"] for r in paths), dict(REVIEW=69, UNKNOWN=2, FP=26, TP=3))
        self.assertEqual(Counter(r["verdict"] for r in sources), dict(REVIEW=34, FP=6))
        self.assertEqual([k for k, r in by_draw.items() if r["a"] != r["b"]], ["P023", "P063", "P089"])
        self.assertIn("trst_ni", by_draw["P063"]["evidence"])

    def test_rank_is_independent_of_report_order_and_fanout_is_not_a_source_weight(self):
        pairs = [(f"s{i}", "d") for i in range(50)] + [("hub", f"d{i}") for i in range(120)]
        draws = resample.draws(pairs)
        self.assertEqual(draws, resample.draws(reversed(pairs)))
        self.assertEqual(len(set(draws["path"])), 100)
        self.assertEqual(len(draws["source"]), 40)
        self.assertEqual(len({src for src, _ in draws["source"]}), 40)
        more = resample.draws(pairs + [("hub", "another")])
        self.assertEqual([x[0] for x in draws["source"]], [x[0] for x in more["source"]])

    def test_overlap_is_counted_once_per_sample_and_uncertainty_is_retained(self):
        pairs = [("a", "b"), ("a", "c")]
        labels = [dict(source=src, dest=dst, a="FP", b="REVIEW", verdict="UNKNOWN", evidence="rtl.sv:9")
                  for src, dst in pairs]
        results = resample.score({"path": pairs, "source": pairs[:1]}, labels, {pairs[0]})
        self.assertEqual(results["path"]["verdicts"], {"UNKNOWN": 2})
        self.assertEqual(results["source"]["still_violations"], {"UNKNOWN": 1})
        self.assertEqual(results["path"]["disagreements"], 2)
        for invalid in (labels[:1], labels + labels[:1], [labels[0], dict(labels[1], a="")],
                        [labels[0], dict(labels[1], verdict="safe")], [labels[0], dict(labels[1], evidence=" ")]):
            with self.assertRaises(ValueError):
                resample.score({"path": pairs}, invalid, set())

    def test_endpoint_or_domain_drift_invalidates_the_audit(self):
        rows = [dict(source="a", dest="b", source_domain="c", dest_domain="d",
                     rule="Ac_cdc01", relationship="asynchronous")]
        self.assertEqual(resample.fingerprint(rows), resample.fingerprint([dict(rows[0], id="new")]))
        for field in rows[0]:
            self.assertNotEqual(resample.fingerprint(rows), resample.fingerprint([dict(rows[0], **{field: "new"})]))
