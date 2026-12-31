"""Exercise the scorer with missing, misleading and duplicate evidence."""

import sys
import unittest
from collections import Counter

if __package__:
    from . import score
else:
    import score


def row(dest, category="VIOLATION", rule="Ac_cdc01", sync="none") -> dict[str, object]:
    return {"source": "top.src", "dest": "top." + dest, "category": category, "rule": rule, "sync_type": sync}


class Scores(unittest.TestCase):
    def test_reference_populations_are_fixed(self):
        totals = Counter()
        positives = Counter()
        for family, _, _, _, labels in score.cases():
            totals[family] += len(labels)
            positives[family] += sum(score.POLICY[role][0] in score.ALERT for _, _, role in labels)
        self.assertEqual({k: (n, positives[k]) for k, n in totals.items()}, {
            "counts": (16, 8), "reductions": (16, 8), "tasks/lanes": (20, 5), "tasks/nested": (20, 5),
            "tasks/named": (4, 1), "tasks/output": (8, 2), "tasks/locals": (20, 4), "tasks/masks": (4, 2),
            "routes/bypass": (8, 4), "routes/wide": (48, 18), "routes/readers": (240, 180), "routes/stages": (20, 20),
        })

    def test_missing_and_info_are_distinct(self):
        result = score.empty()
        labels = [("src", "raw", "raw"), ("src", "tap", "tap"), ("src", "clean", "copy"),
                  ("src", "dead", "absent"), ("src", "quiet", "masked")]
        score.add(result, "case", labels, [row("tap", "INFO"), row("dead", "INFO"), row("quiet", "INFO")])
        self.assertEqual((result["fn"], result["tn"]), (2, 3))
        self.assertEqual(len(result["omitted"]), 2)  # raw and missing clean-chain INFO
        self.assertEqual(len(result["missing_info"]), 1)
        self.assertEqual(len(result["unexpected_info"]), 1)  # masked permits INFO
        self.assertEqual(len(result["alert_as_info"]), 1)

    def test_count_alert_once_and_keep_rule_errors_visible(self):
        result = score.empty()
        labels = [("src", "first", "tap"), ("src", "dead", "absent"), ("src", "other", "raw")]
        score.add(result, "case", labels, [row("first"), row("first"), row("dead", "CAUTION"),
                                          row("child.other"), row("other", "INFO", "Setup_trace")])
        self.assertEqual((result["tp"], result["fn"], result["fp"], result["tn"]), (1, 1, 1, 0))
        for field in ("duplicates", "wrong_rule", "missing", "extra", "unexpected"):
            self.assertEqual(len(result[field]), 1, field)

    def test_duplicate_reference_and_failed_analysis_do_not_score(self):
        with self.assertRaises(ValueError):
            score.add(score.empty(), "case", [("src", "f", "raw")] * 2, [])
        with self.assertRaises(ValueError):
            score.add(score.empty(), "case", [("src", "f", "raw")], [row("f", "WAIVED")])
        with self.assertRaises(RuntimeError):
            score.analyze(sys.executable, "module top; endmodule", [])

    def test_stage_label_checks_the_count_even_with_correct_sync_type(self):
        result = score.empty()
        report = row("first", "CAUTION", "Ac_cdc04", "three_ff")
        report["sync_stages"] = 2
        score.add(result, "case", [("src", "first", "depth3")], [report])
        self.assertEqual(result["tp"], 1)
        self.assertEqual(len(result["wrong_depth"]), 1)


if __name__ == "__main__":
    unittest.main()
