"""Mutate individual predictions without needing a simulator or an svlens binary."""

import unittest

if __package__:
    from .score import score
else:
    from score import score


def evaluate(name, *rows):
    return score(name, [{"connections" if name == "reduction" else "issues": rows}])


class Scorecard(unittest.TestCase):
    def test_empty_reports_cannot_erase_missing_labels(self):
        for name, positive, negative in (
            ("width", 24, 24), ("multidriver", 12, 7), ("undriven", 12, 8),
            ("reduction", 60, 60), ("open", 23, 11),
        ):
            result = evaluate(name)
            self.assertEqual((result["labels"], result["fn"], result["tn"]),
                             (positive + negative, positive, negative), name)
            self.assertEqual(len(result["missing"]), positive)
            self.assertEqual(result["evidence"]["exact"], 0)

    def test_wrong_or_duplicate_bits_do_not_change_detection(self):
        key = "masked_inputs.u_inverted.i"
        issue = {"type": "UNDRIVEN_INPUT", "port": key, "severity": "ERROR",
                 "undriven_bits": [{"low": 4, "high": 7}]}
        self.assertEqual(evaluate("undriven", issue)["evidence"]["exact"], 1)
        for mutation in ([{"low": 4, "high": 6}], issue["undriven_bits"] * 2, []):
            result = evaluate("undriven", dict(issue, undriven_bits=mutation))
            self.assertEqual(result["tp"], 1)
            self.assertEqual(result["evidence"]["wrong"], [key])

    def test_duplicate_edge_and_extra_control(self):
        edge = {"source": "parity_pins.cfg.q[1:0]", "dest": "parity_pins.u_inline_p.i",
                "source_bits": {"low": 1, "high": 1}, "dest_bits": {"low": 0, "high": 0},
                "kind": "approximate"}
        result = evaluate("reduction", edge, edge, dict(edge, source_bits=edge["dest_bits"]))
        self.assertEqual([result[k] for k in ("tp", "fn", "fp", "tn")], [1, 59, 1, 59])
        self.assertEqual(len(result["duplicates"]), 1)
        self.assertEqual(len(result["extra"]), 1)
        self.assertEqual(result["evidence"]["exact"], 0)
        self.assertEqual(evaluate("reduction", dict(edge, kind="direct"))["evidence"]["exact"], 0)

    def test_two_driver_sites_cannot_be_the_same_or_incomplete(self):
        key = "top.asc"
        site = {"line": 35, "column": 16, "low": 0, "high": 3, "file": "packed.sv"}
        issue = {"type": "MULTIPLE_DRIVERS", "severity": "ERROR", "port": key,
                 "driver_overlap": [{"low": 0, "high": 3}]}
        for other in (site, {}, dict(site, column=1), dict(site, high=2)):
            result = evaluate("multidriver", dict(issue, driver_sites=[site, other]))
            self.assertEqual(result["tp"], 1)
            self.assertEqual(result["evidence"]["wrong"], [key])

    def test_width_destination_survives_incorrect_diagnosis(self):
        issue = {"type": "WIDTH_MISMATCH", "dest": {"instance": "packed_casts.u_padded", "port": "i"},
                 "severity": "ERROR", "port": "packed_casts.tx.q", "detail": "bits [7:4] lost"}
        edge = {"source": "packed_casts.tx.q[7:0]", "dest": "packed_casts.u_padded.i[7:0]",
                "source_bits": {"low": 0, "high": 3}, "dest_bits": {"low": 0, "high": 3},
                "kind": "direct", "narrowing": {"net": "packed_casts.a", "width": 4, "cast": True}}
        for edges in ([edge], [edge, edge], [dict(edge, narrowing={})],
                      [dict(edge, source_bits={"low": 0, "high": 2})]):
            result = score("width", [{"issues": [issue], "connections": edges}])
            self.assertEqual(result["tp"], 1)
            self.assertEqual(result["evidence"]["exact"], int(edges == [edge]))

    def test_missing_open_site_and_intentional_absence(self):
        issue = {"type": "DANGLING_OUTPUT", "port": "macro_pins.u_pasted.busy",
                 "severity": "WARN", "file": "pins.sv", "line": 38, "column": 43}
        omitted = dict(issue, port="macro_pins.u_omit.busy")
        result = evaluate("open", issue, omitted, dict(issue, port="macro_pins.fake.busy"))
        self.assertEqual(result["tp"], 2)
        self.assertEqual(result["unexpected"], ["macro_pins.fake.busy"])
        self.assertEqual(result["evidence"]["wrong"], [omitted["port"]])
        self.assertEqual(result["evidence"]["exact"], 1)


if __name__ == "__main__":
    unittest.main()
