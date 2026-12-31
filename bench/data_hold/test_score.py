"""Exercise the benchmark denominator and verdict mapping without running svlens."""

import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import score
else:
    import score


class ScoreTest(unittest.TestCase):
    def test_reference_grid(self):
        path = Path(__file__).with_name("sweep.csv")
        rows = path.read_text().splitlines()
        labels = score.read_labels(path)
        self.assertEqual(len(labels), 26)
        self.assertEqual(sum(row["data_hold"] == "violated" for row in labels), 17)
        with tempfile.TemporaryDirectory() as tmp:
            sample = Path(tmp, "test.csv")
            for bad in (rows[:-1], rows[:-1] + [rows[1]], rows + [rows[1]],
                        [rows[0], rows[1].replace("reached", "unknown"), *rows[2:]],
                        [rows[0], rows[1].replace("violated", "proven"), *rows[2:]]):
                sample.write_text("\n".join(bad))
                with self.assertRaises(ValueError):
                    score.read_labels(sample)

    def test_match_both_endpoints(self):
        row = {"source": "staged.data_a", "dest": "staged.data_b", "category": "VIOLATION",
               "hold_check": {"status": "violated", "periodic": {"status": "proven"}}}
        others = [dict(row, source="other.data_a"), dict(row, dest="staged.data_b[1]")]
        self.assertEqual(score.verdicts(others), ("missing", "missing"))
        self.assertEqual(score.verdicts([*others, row]), ("violated", "proven"))
        self.assertEqual(score.verdicts([row, row]), ("ambiguous", "ambiguous"))
        self.assertEqual(score.verdicts([dict(row, hold_check=None)]), ("unsupported", "unsupported"))
        row["hold_check"] = {"status": "violated"}
        self.assertEqual(score.verdicts([row]), ("violated", "unsupported"))
        row["hold_check"] = {"status": "unproven"}
        self.assertEqual(score.verdicts([row]), ("unproven", "unproven"))
        row["hold_check"] = {"status": "conditional"}
        self.assertEqual(score.verdicts([row]), ("unproven", "unproven"))
        row["hold_check"] = {"status": "proven"}
        self.assertEqual(score.verdicts([row]), ("proven", "proven"))

    def test_same_reference_for_both_models(self):
        actual = ["violated"] * 17 + ["proven"] * 9
        free = score.metrics(actual, ["violated"] * 26)
        self.assertEqual(free["FPR"], 1)
        self.assertEqual(free["precision"], 17 / 26)
        periodic = score.metrics(actual, actual)
        self.assertEqual(periodic["FPR"], 0)
        self.assertEqual(periodic["precision"], 1)
        self.assertEqual(periodic["detection_rate"], 1)

    def test_undecided_paths(self):
        actual = ["violated"] * 17 + ["proven"] * 9
        predicted = ["violated"] * 14 + ["proven", "missing", "unproven"]
        predicted += ["violated"] * 2 + ["proven"] * 5 + ["ambiguous", "unsupported"]
        result = score.metrics(actual, predicted)
        self.assertEqual([result[k] for k in ("TP", "FP", "TN", "FN")], [14, 2, 5, 1])
        self.assertEqual(result["detection_rate"], 14 / 17)
        self.assertEqual(result["precision"], 14 / 16)
        self.assertEqual(result["FPR"], 2 / 7)
        for key in ("missing", "ambiguous", "unproven", "unsupported"):
            self.assertEqual(result[key], 1)
        empty = score.metrics(actual, ["missing"] * 26)
        self.assertEqual(empty["detection_rate"], 0)
        self.assertIsNone(empty["FPR"])
        self.assertIsNone(empty["precision"])
        with self.assertRaises(ValueError):
            score.metrics(actual, predicted[:-1])


if __name__ == "__main__":
    unittest.main()
