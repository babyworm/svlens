"""Scoring mutations need only the public labels and Python."""

import csv
import json
import tempfile
import unittest
from pathlib import Path

from grade import EXPECTED, compare, read_report


def predictions():
    with EXPECTED.open(newline="") as stream:
        for item in csv.DictReader(stream):
            row: dict = {"kind": "direct"}
            for end in ("source", "dest"):
                width = int(item[end + "_width"])
                low = int(item[end + "_low"])
                row[end] = item[end] + (f"[{width - 1}:0]" if width > 1 else "")
                row[end + "_bits"] = {"low": low, "high": low + int(item["width"]) - 1}
            yield row


class ArrayPaths(unittest.TestCase):
    def test_order_independent(self):
        result = compare(reversed(list(predictions())))
        total = result["total"]
        self.assertEqual((total["tp"], total["tn"], total["fp"], total["fn"]), (260, 4804, 0, 0))
        self.assertEqual((total["matched_bits"], total["exact_pairs"]), (14472, 260))

    def test_empty(self):
        result = compare([])
        self.assertEqual((len(result["missing"]), result["total"]["missing_bits"]), (260, 14472))
        self.assertEqual(result["total"]["tn"], 4804)

    def test_wrong_usb_fifo(self):
        row = next(r for r in predictions() if "u_usbdev" in r["source"] and "gen_dfifo" in r["source"])
        row["source"] = row["source"].replace("[1]", "[0]")
        self.assertEqual(compare([row])["families"]["usb"]["fp"], 1)

    def test_approximate_or_unmapped_is_not_exact(self):
        row = next(predictions())
        result = compare([dict(row, kind="approximate")])
        self.assertEqual(result["total"]["fn"], 260)
        self.assertEqual(len(result["approximate_only"]), 1)
        del row["source_bits"]
        coarse = compare([row])
        self.assertEqual(coarse["total"]["tp"], 1)
        self.assertEqual(len(coarse["unmapped"]), 1)
        self.assertEqual(coarse["total"]["matched_bits"], 0)

    def test_id_shift_and_duplicate(self):
        rows = list(predictions())
        changed = next(r for r in rows if r["source_bits"] == {"low": 90, "high": 95})
        changed["dest_bits"] = changed["source_bits"]
        result = compare(rows)
        self.assertEqual(result["total"]["tp"], 260)
        self.assertEqual((result["total"]["missing_bits"], result["total"]["extra_bits"]), (6, 6))
        repeated = compare([*predictions(), next(predictions())])
        self.assertEqual((repeated["total"]["duplicate_bits"], repeated["total"]["exact_pairs"]), (90, 259))

    def test_wrong_host_and_neighboring_slot(self):
        rows = list(predictions())
        row = next(r for r in rows if r["dest"].endswith("u_sm1_23.tl_h_i[320:0]"))
        row["dest"] = row["dest"].replace("u_sm1_23", "u_sm1_25")
        total = compare(rows)["total"]
        self.assertEqual((total["tp"], total["fp"], total["fn"]), (259, 1, 1))
        self.assertEqual((total["missing_bits"], total["extra_bits"]), (107, 107))

        rows = list(predictions())
        row = next(r for r in rows if r["dest"].endswith("u_sm1_23.tl_h_i[320:0]"))
        row["dest_bits"] = {"low": 107, "high": 213}
        total = compare(rows)["total"]
        self.assertEqual((total["tp"], total["fp"], total["exact_pairs"]), (260, 0, 259))
        self.assertEqual((total["missing_bits"], total["extra_bits"]), (107, 107))

    def test_report_count(self):
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "report.json"
            doc = {"top": "top_earlgrey", "summary": {"connections_analyzed": 1}, "connections": []}
            report.write_text(json.dumps(doc))
            with self.assertRaises(ValueError):
                list(read_report(report))


if __name__ == "__main__":
    unittest.main()
