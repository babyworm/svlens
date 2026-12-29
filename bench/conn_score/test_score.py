"""Mutate individual predictions without needing a simulator or an svlens binary."""

import unittest

if __package__:
    from .score import array_scores, score
else:
    from score import array_scores, score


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


def span(lo, hi):
    return {"low": lo, "high": hi}


def edge(source, src, dst, kind="direct"):
    return {"source": source, "dest": "top.r.d[7:0]", "kind": kind,
            "source_bits": span(*src), "dest_bits": span(*dst)}


class ArrayScorecard(unittest.TestCase):
    def test_fixed_denominators_even_without_predictions(self):
        empty = array_scores({})
        for name, tp, tn, bits in (
            ("array_pairs", 12, 84, 48), ("direction_pairs", 14, 21, 60),
            ("loop_pairs", 9, 9, 72), ("loop_selectors", 2, 7, 12),
            ("prefix_pairs", 68, 60, 68),
            ("array_gaps", 4, 4, 0), ("array_drivers", 4, 4, 0),
            ("direction_gaps", 1, 6, 0), ("loop_gaps", 2, 7, 0),
        ):
            row = empty[name]
            self.assertEqual((row["fn"], row["tn"]), (tp, tn), name)
            if bits:
                self.assertEqual(row["bits"]["expected"], bits, name)
                self.assertEqual(len(row["bits"]["missing"]), bits)
                self.assertIsNone(row["bits"]["precision"])

    def test_prefix_matrix_counts_the_last_write(self):
        rows = [dict(edge(f"top.s{i}.q", (0, 0), (0, 0), "approximate"), dest="top.r2.d") for i in (2, 3)]
        result = array_scores({"prefix_overwritten": {"connections": rows}})["prefix_pairs"]
        self.assertEqual((result["tp"], result["fn"], result["fp"], result["tn"]), (1, 67, 1, 59))
        self.assertEqual(result["bits"]["matched"], 1)

    def test_reverse_unlabeled_and_wrong_target(self):
        source, dest = "top.fill[1].active.u.q[3:0]", "top.missing.d[7:0]"
        hit = dict(edge(source, (0, 3), (0, 3)), dest=dest)
        other = dict(hit, dest="top.arr.d[7:0]")
        reverse = dict(hit, source=dest, dest=source)
        result = array_scores({"array": {"connections": [hit, other, reverse]}})["array_pairs"]
        self.assertEqual((result["tp"], result["fp"], result["unexpected"]), (1, 1, []))
        self.assertEqual(result["bits"]["precision"], 0.5)

    def test_wrong_direction_and_missing_ranges(self):
        src, dst = "array_directions.p0.q", "array_directions.manual.d"
        hit = dict(edge(src + "[3:0]", (0, 3), (4, 7)), dest=dst + "[7:0]")
        for row, extra in ((hit, 4), ({"source": src, "dest": dst, "kind": "direct"}, 0)):
            out = array_scores({"direction": {"connections": [row]}})["direction_pairs"]
            self.assertEqual((out["tp"], out["evidence"]["exact"]), (1, 0))
            self.assertEqual(len(out["bits"]["extra"]), extra)

    def test_generated_overlaps_and_gap_intervals(self):
        site = dict(span(4, 7), file="arrays.sv", line=18, column=36, port="top.writers[0].u.q")
        other = dict(site, port="top.writers[1].u.q")
        overlap = {"type": "MULTIPLE_DRIVERS", "port": "top.block", "severity": "ERROR",
                   "driver_overlap": [span(4, 7)], "driver_sites": [site, other]}
        gap = {"type": "UNDRIVEN_INPUT", "port": "top.missing.d", "severity": "ERROR",
               "undriven_bits": [span(6, 7), span(4, 5)]}
        out = array_scores({"array": {"issues": [overlap, gap]}})
        for key in ("array_gaps", "array_drivers"):
            self.assertEqual(out[key]["evidence"]["exact"], 1)
        bad = [dict(overlap, driver_sites=[site, site]), dict(overlap, port="top.switched"),
               dict(gap, undriven_bits=[span(4, 6), span(6, 7)])]
        out = array_scores({"array": {"issues": bad}})
        self.assertEqual(out["array_drivers"]["evidence"]["exact"], 0)
        self.assertEqual(out["array_drivers"]["extra"], ["top.switched"])
        self.assertEqual(out["array_gaps"]["evidence"]["exact"], 0)

    def test_mixed_copy_conditional_duplicate_and_gap(self):
        src = "top.ta.q[7:0]"
        rows = [edge(src, (0, 3), (0, 3)), edge(src, (4, 7), (4, 7), "approximate"),
                edge(src, (0, 3), (4, 7), "approximate")]
        for edges, correct in ((rows, 1), (rows + rows[:1], 0), (rows[:2] + [dict(rows[2], kind="direct")], 0)):
            out = array_scores({"equal_low": {"connections": edges}})["loop_pairs"]
            self.assertEqual((out["tp"], out["bits"]["matched"]), (1, 12))
            self.assertEqual(out["evidence"]["exact"], correct)
        gap = {"port": "top.r.d", "type": "UNDRIVEN_INPUT", "severity": "ERROR",
               "undriven_bits": [span(0, 3)]}
        result = array_scores({"skipped": {"issues": [gap]}, "copy": {"issues": [gap]}})["loop_gaps"]
        self.assertEqual((result["tp"], result["fp"], result["evidence"]["exact"]), (1, 1, 0))

    def test_selector_hit_optional_ranges_mixed_keys_and_extra_bits(self):
        raw = {"source": "top.s.q", "dest": "top.r.d[7:0]", "kind": "approximate"}
        def predict(**extra):
            out = array_scores({"equal_low": {"connections": [dict(raw, **extra)]}})["loop_selectors"]
            self.assertEqual((out["tp"], out["fp"]), (1, 0))
            return out["bits"]
        valid = {"source_bit": 0, "dest_bits": [span(4, 7)]}
        self.assertEqual(len(predict()["unavailable"]), 1)
        self.assertEqual(predict(selector_bits=[valid])["matched"], 4)
        self.assertEqual(predict(selector_bits=[{"dest_bits": [span(4, 7)]}])["matched"], 4)
        self.assertEqual(predict(selector_bits=[dict(valid, dest_bits=[span(4, 6)])])["matched"], 3)
        self.assertEqual(len(predict(selector_bits=[valid, valid])["duplicates"]), 4)
        mixed = predict(selector_bits=[dict(valid, dest_bits=[span(0, 1), span(4, 5)])])
        self.assertEqual((mixed["matched"], mixed["precision"]), (2, 0.5))
        self.assertEqual(len(mixed["extra"]), 2)
        direct = predict(selector_bits=[valid], kind="direct")
        self.assertEqual(len(direct["wrong_kind"]), 4)
        self.assertEqual(len(predict(selector_bits=[dict(valid, dest_bits=[span(0, 7)])])["extra"]), 4)
        self.assertEqual(len(predict(selector_bits=[valid], source_bits=span(0, 0))["invalid"]), 1)
        self.assertEqual(len(predict(selector_bits=[dict(valid, source_bit=1)])["invalid"]), 1)


if __name__ == "__main__":
    unittest.main()
