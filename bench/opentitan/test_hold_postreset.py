"""Coverage and negative controls for the Earlgrey post-reset regression."""

import csv
import io
import tempfile
import unittest
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

if __package__:
    from . import hold_postreset as audit
else:
    import hold_postreset as audit


def row(source, dest, after, category="INFO"):
    return {
        "source": source,
        "dest": dest,
        "after": after,
        "after_category": category,
        "before": "unproven",
        "before_category": "VIOLATION",
    }


class PostResetTest(unittest.TestCase):
    def test_full_reference_is_independent_of_report(self):
        pairs = audit.reference()
        self.assertEqual(len(pairs), 454)
        self.assertEqual(
            Counter(pairs.values()),
            {
                "irq.ia": 114,
                "irq.ip_o": 114,
                "irq.src_q": 114,
                "spi.both": 25,
                "spi.dest": 5,
                "spi.source": 17,
                "spi.neither": 32,
                "sysrst": 33,
            },
        )
        self.assertEqual(Counter(r["result"] for r in audit.compare(pairs, [])), {"missing": 454})

    def test_join_after_only_and_preserve_fifo_violation(self):
        pairs = {("a", "x"): "irq.ia", ("a", "y"): "irq.src_q", ("b", "x"): "sysrst"}
        rows = [
            row("outside", "x", "unproven"),
            row("b", "x", "reset_invariant", "VIOLATION"),
            row("a", "y", "direct"),
            row("a", "x", "reset_invariant"),
        ]
        self.assertEqual([r["result"] for r in audit.compare(pairs, rows)], ["match"] * 3)
        rows[1]["after_category"] = "INFO"
        rows[2]["after"] = "reset_invariant"
        self.assertEqual(
            Counter(r["result"] for r in audit.compare(pairs, rows)), {"match": 1, "mismatch": 2}
        )

    def test_neither_rejects_reset_credit_and_missing_checks(self):
        pairs = {("a", "x"): "spi.neither"}
        for after, expected in (
            ("reset_held", "mismatch"),
            ("unproven", "match"),
            ("reset_invariant", "match"),
            ("violated", "match"),
            ("ambiguous", "duplicate"),
            ("no_check", "missing"),
            ("missing", "missing"),
            ("", "missing"),
        ):
            with self.subTest(after=after):
                (result,) = audit.compare(pairs, [row("a", "x", after)])
                self.assertEqual(result["result"], expected)

    def test_cli_lists_all_failures_and_keeps_one_row_per_case(self):
        rows = []
        expected = {
            "irq.ia": "reset_invariant",
            "irq.ip_o": "reset_invariant",
            "irq.src_q": "direct",
            "spi.both": "no_path",
            "spi.dest": "no_path",
            "spi.source": "reset_held",
            "spi.neither": "unproven",
            "sysrst": "reset_invariant",
        }
        for (source, dest), group in audit.reference().items():
            rows.append(
                row(source, dest, expected[group], "VIOLATION" if group == "sysrst" else "INFO")
            )
        with (
            tempfile.TemporaryDirectory() as tmp,
            redirect_stdout(io.StringIO()),
            redirect_stderr(io.StringIO()),
        ):
            path, out = Path(tmp) / "diff.csv", Path(tmp) / "result.csv"
            for errors in (False, True):
                if errors:
                    rows.pop()
                    rows[0]["after"] = "unproven"
                    rows.append(rows[1])
                with path.open("w", newline="") as stream:
                    writer = csv.DictWriter(stream, list(rows[0]))
                    writer.writeheader()
                    writer.writerows(rows)
                self.assertEqual(audit.main([str(path), "--csv", str(out)]), int(errors))
                with out.open() as stream:
                    results = Counter(r["result"] for r in csv.DictReader(stream))
                if errors:
                    self.assertEqual(
                        results, {"match": 451, "mismatch": 1, "missing": 1, "duplicate": 1}
                    )
                else:
                    self.assertEqual(results, {"match": 454})


if __name__ == "__main__":
    unittest.main()
