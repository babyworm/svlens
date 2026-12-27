"""A smaller report alone cannot establish that more transfers are safe."""

import csv
import json
import subprocess
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path

from hold_diff import check_removal, compare, index, population_errors


def crossing(source, status, **extra):
    row: dict = dict(
        source=source,
        dest="out",
        rule="Ac_cdc01",
        sync_type="none",
        category="INFO",
        **extra,
    )
    if status:
        row["hold_check"] = {"status": status}
        if status == "unproven":
            row["hold_check"]["step_limit"] = {"phase": "reset"}
    return row


class HoldDiff(unittest.TestCase):
    def test_last_resource_wins_over_previous_step_phase(self):
        old = crossing("a", "unproven")
        new = crossing("a", "unproven")
        old["hold_check"]["resource_limit"] = {"phase": "transition", "kind": "depth"}
        new["hold_check"] = {"status": "unproven", "resource_limit": {"phase": "capture", "kind": "bdd_nodes"}}
        row, = compare(index([old]), index([new]))
        self.assertEqual((row["before_phase"], row["after_phase"]), ("transition", "capture"))
        self.assertEqual(len(row), 10)

    def test_stops_are_joined_by_pair_without_mixing_attempts(self):
        old = crossing("a", "unproven")
        old["hold_check"]["step_limit"].update(budget=11, spent=10, requested=2, peak_rings=4)
        new = crossing("a", "unproven")
        new["hold_check"].update(
            step_limit=old["hold_check"]["step_limit"],
            resource_limit={"phase": "capture", "kind": "bdd_nodes", "limit": 64, "budget": 121,
                            "spent": 67, "tracked_bits": 0, "peak_rings": 0})
        before = [old, crossing("b", "proven"), crossing("c", "unproven"), crossing("d", "proven")]
        after = [crossing("c", "proven"), crossing("b", "unproven"), new, crossing("d", "proven")]
        after[1]["hold_check"] = {"status": "unproven"}
        for items in (before, after):
            items += [crossing("e", "unproven"), crossing("e", "proven")]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for file, rows in (("old", before), ("new", after)):
                (root / file).write_text(json.dumps({"crossings": rows}))
            args = [sys.executable, "-B", str(Path(__file__).with_name("hold_diff.py")),
                    str(root / "old"), str(root / "new"), "--csv", str(root / "diff.csv"), "--stops-csv"]
            stops = root / "stops.csv"
            run = subprocess.run([*args, str(stops)], capture_output=True, check=False)
            self.assertEqual(run.returncode, 0, run.stderr)
            with stops.open() as stream:
                a, b, c = csv.DictReader(stream)
            self.assertEqual([x["source"] for x in (a, b, c)], ["a", "b", "c"])
            self.assertEqual((a["before_kind"], a["before_requested"], a["before_limit"]), ("steps", "2", "11"))
            self.assertEqual((a["after_kind"], a["after_limit"], a["after_phase"]), ("bdd_nodes", "64", "capture"))
            self.assertEqual((a["after_budget"], a["after_spent"], a["after_requested"]), ("121", "67", ""))
            self.assertEqual((a["after_peak_rings"], a["after_tracked_bits"]), ("0", "0"))
            self.assertEqual((b["before_kind"], b["after_kind"], b["after"]), ("", "", "unproven"))
            self.assertEqual((c["before_peak_rings"], c["after_peak_rings"]), ("", ""))
            collision = subprocess.run([*args, str(root / "diff.csv")], capture_output=True, check=False)
            self.assertEqual(collision.returncode, 2)

    def test_source_invariant_keeps_the_path_and_is_not_a_mux_proof(self):
        row = crossing("held", "proven")
        for proof in ("source_invariant", "reset_invariant", "reset_held", "reset_masked", "receiver_invariant",
                      "mode_masked", "settled_invariant", "completion_invariant"):
            with self.subTest(proof=proof):
                row["hold_check"] = {"status": "proven", proof: True}
                self.assertEqual(index([row])[("held", "out")][0], proof)

    def test_lane_proof_is_separate_from_whole_word_retention(self):
        row = crossing("event", "proven")
        row["hold_check"]["invariant_bits"] = ["event[3]"]
        self.assertEqual(index([row])[("event", "out")][0], "lane_invariant")

    def test_case_removal_is_not_confounded_with_another_mode(self):
        levels = {"top.en": 0, "top.sel[1]": 1, "top.pin": 1}
        resets = {"top.rst_n": {"active": 0, "synchronous": False}}
        before = (levels, resets)
        after = ({"top.pin": 1}, resets)
        pins = ["top.en", "top.sel[1]"]
        check_removal(before, after, pins)
        for other in (({}, resets), ({"top.pin": 0}, resets), ({"top.pin": 1}, {}),
                      ({"top.pin": 1, "top.x": 0}, resets), before):
            with self.assertRaises(ValueError):
                check_removal(before, other, pins)
        with self.assertRaises(ValueError):
            check_removal(before, after, [*pins, "top.missing"])

    def test_case_removal_requires_compatible_valid_reports(self):
        report = {"version": "1.8", "tool_version": "0.5.4",
                  "clock_case_analysis": {"keep": 1},
                  "sgdc_reset_declarations": {"rst": {"active": 0, "synchronous": False}},
                  "crossings": [crossing("a", "unproven")]}
        before = dict(report, clock_case_analysis={"keep": 1, "drop": 0})
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            old, new = root / "old.json", root / "new.json"
            args = [sys.executable, "-B", str(Path(__file__).with_name("hold_diff.py")),
                    str(old), str(new), "--csv", str(root / "diff.csv")]

            def run(data, removal=True):
                old.write_text(json.dumps(before))
                new.write_text(json.dumps(data))
                opts = ["--without-case", "drop"] if removal else ["--require-same-pairs"]
                return subprocess.run(args + opts, capture_output=True, check=False).returncode

            self.assertEqual(run(report), 0)
            self.assertEqual(run(dict(report, tool_version="0.4"), False), 0)
            for changed in ({"version": "1.7"}, {"tool_version": "0.4"}, {"tool_version": None},
                            {"clock_case_analysis": {"keep": True}},
                            {"sgdc_reset_declarations": {"rst": {"active": False, "synchronous": False}}},
                            {"sgdc_reset_declarations": {"rst": {"active": 0, "synchronous": 0}}},
                            {"crossings": [crossing("a", "invalid")]}):
                with self.subTest(changed=changed):
                    self.assertEqual(run({**report, **changed}), 2)
            before["clock_case_analysis"] = {"drop": 0}
            after = report.copy()
            del after["clock_case_analysis"]
            self.assertEqual(run(after), 0)

    def test_missing_check_keeps_its_structural_evidence(self):
        checked = crossing("dmcontrol", "unproven")
        raw = dict(crossing("dmcontrol", None), rule="Ac_cdc04", category="CAUTION")
        row, = compare(index([checked]), index([raw]))
        self.assertEqual((row["after"], row["after_rule"], row["after_category"]),
                         ("no_check", "Ac_cdc04", "CAUTION"))
        self.assertTrue(population_errors(Counter(), Counter(), [row]))
        # Conflicting tags have no unique attribution, even with duplicate rows.
        other = dict(raw, rule="Ac_cdc05", category="VIOLATION")
        for rows in ([raw, raw, other], [other, raw, raw]):
            self.assertEqual(index(rows)[("dmcontrol", "out")], ("no_check", "", "", ""))
            self.assertEqual(index([*rows, checked]), index([checked]))
            self.assertEqual(index([checked, *rows]), index([checked]))

    def test_keep_absent_and_new_endpoints_separate(self):
        first = [
            crossing(src, "unproven")
            for src in ["old", "direct", "unused", "safe", "split"]
        ]
        last = [
            crossing("new", "violated"),
            crossing("direct", None),
            crossing("unused", "proven"),
            crossing("safe", "proven"),
            crossing("split", "conditional"),
        ]
        last[3]["sync_type"] = "mux_sync"
        rows = list(compare(index(first), index(last)))
        self.assertEqual(
            Counter((r["before"], r["after"]) for r in rows),
            Counter(
                [
                    ("missing", "violated"),
                    ("unproven", "missing"),
                    ("unproven", "no_check"),
                    ("unproven", "no_path"),
                    ("unproven", "stable"),
                    ("unproven", "conditional"),
                ]
            ),
        )
        self.assertEqual(sum(r["before_phase"] == "reset" for r in rows), 5)

    def test_another_rule_on_the_same_pair_has_no_hold_check(self):
        check = crossing("a", "unproven")
        structural = crossing("a", None)
        structural["rule"] = "Ac_cdc12"
        self.assertEqual(index([structural, check]), index([check, structural]))
        self.assertEqual(index([structural, check]), index([check]))

    def test_ambiguous_endpoint_cannot_establish_a_proof(self):
        first = [crossing("a", "unproven")]
        last = [crossing("a", "proven"), crossing("a", "unproven")]
        self.assertEqual(next(compare(index(first), index(last)))["after"], "ambiguous")
        self.assertEqual(list(compare(index([crossing("a", None)]), index([]))), [])

    def test_copy_stays_visible_without_counting_as_a_proof(self):
        old = index([crossing("irq", "unproven")])
        new = index([crossing("irq", None, direct_capture=True)])
        self.assertEqual(next(compare(old, new))["after"], "direct")
        gated = index([crossing("irq", "unproven", direct_capture=True)])
        self.assertEqual(next(compare(old, gated))["after"], "unproven")

    def test_same_population_checks_all_raw_pairs_and_hold_coverage(self):
        base = [crossing("a", "unproven"), crossing("raw", None), crossing("raw", None)]
        same = [crossing("raw", None), crossing("a", "proven"), crossing("raw", None)]

        def errors(after):
            def counts(rows):
                return Counter((r["source"], r["dest"]) for r in rows)

            return population_errors(counts(base), counts(after), list(compare(index(base), index(after))))

        self.assertFalse(errors(same))
        self.assertTrue(errors(same[:-1]))
        self.assertTrue(errors([*same[:-1], crossing("other", None)]))
        self.assertTrue(errors([crossing("a", None), *base[1:]]))
        self.assertTrue(errors([crossing("a", "violated"), crossing("raw", "unproven"), base[1]]))
        self.assertTrue(errors([base[0], crossing("raw", "unproven"), crossing("raw", "proven")]))
