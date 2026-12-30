import ast
import contextlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
sys.path.insert(0, str(SCRIPTS))
import report_convert
from report_convert import (PathMapper, python_version_error, to_pr_comment,
                            to_pr_comments, to_sarif)

SYNCHRONIZED = {"id": "INFO-1", "category": "INFO", "rule": "Ac_cdc01",
                "source": "two_ff_sync.q_a", "dest": "two_ff_sync.sync_ff1",
                "sync_type": "two_ff", "recommendation": "",
                "rationale": "Source and destination domains are treated as "
                             "asynchronous; CDC synchronization is required.",
                "dest_file": "rtl/sync.sv", "dest_line": 12}


def run_main(*argv):
    """Run main(); return (exit status, stdout, stderr)."""
    stdout, stderr = io.StringIO(), io.StringIO()
    status = 0
    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
        try:
            report_convert.main([str(arg) for arg in argv])
        except SystemExit as exit:
            status = exit.code
    return status, stdout.getvalue(), stderr.getvalue()


class AgentReviewTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.cdc = self.root / "cdc.json"
        self.conn = self.root / "conn.json"
        self.row: dict = dict(SYNCHRONIZED, id="VIOLATION-7", category="VIOLATION",
                        source_file="src.sv", source_line=8, sync_type="none",
                        source_domain="A", dest_domain="B", capture_conditions=["load"],
                        hold_check={"status": "unproven", "step_limit": {"budget": 12}})
        self.issue: dict = {"severity": "ERROR", "type": "WIDTH_MISMATCH", "port": "top.q",
                      "detail": "32 to 16", "file": "top.sv", "line": 4,
                      "dest": {"instance": "top.u", "port": "data", "width": 16}}
        self.write([self.row, dict(self.row, id="VIOLATION-8", dest="top.r"), SYNCHRONIZED,
                    dict(self.row, id="WAIVED-1", category="WAIVED")], [self.issue])

    def write(self, rows, issues):
        self.cdc.write_text(json.dumps({"crossings": rows, "clock_case_analysis": {"top.mode": 1}}))
        self.conn.write_text(json.dumps({"issues": issues, "top": "top"}))

    def run_agent(self, *args, error=False):
        rc, out, err = run_main("--format", "agent", "--cdc", self.cdc, "--conn", self.conn,
                                "--repo-root", self.root, *args)
        self.assertEqual(rc, 2 if error else 0, err)
        if error:
            self.assertIn("error:", err)
            return {}
        return json.loads(out)

    def compare(self, *args, error=False):
        return self.run_agent("--before-cdc", self.root / "old-cdc.json",
                              "--before-conn", self.root / "old-conn.json", *args, error=error)

    def baseline(self, rows, issues=()):
        self.write(rows, issues)
        shutil.copy(self.cdc, self.root / "old-cdc.json")
        shutil.copy(self.conn, self.root / "old-conn.json")

    def task_notice(self, **fields):
        notice = {"id": "INFO-SETUP-1", "category": "INFO", "rule": "Setup_task",
                  "source": "top.receive", "dest": "top.q", "source_domain": "", "dest_domain": "",
                  "source_file": "top.sv", "source_line": 11, "source_column": 34,
                  "dest_file": "top.sv", "dest_line": 9, "dest_column": 14,
                  "task_limit": {"kind": "write_value", "signal": "top.q"}}
        return {**notice, **fields}

    def test_task_review_keeps_native_level_keys_and_three_distinct_sites(self):
        context = {"target_kind": "register", "cause": "loop_step", "file": "helper.sv", "line": 6, "column": 32}
        row = self.task_notice(task_context=context)
        other = [SYNCHRONIZED, dict(row, category="WAIVED"), dict(row, rule="Setup_trace"),
                 dict(row, task_limit=None)]
        self.write([row, *other], [])
        report = self.run_agent()
        self.assertEqual((report["active"], report["counts"]), (1, {"INFO": 1}))
        group, = report["groups"]
        self.assertEqual((group["level"], group["review_level"]), ("INFO", "warning"))
        self.assertNotIn("hold_status", group)
        # IDs from this same report with --include-info before promotion.
        self.assertEqual(group["group"], "b8611cc29bc12c9fce0f3531")
        member, = self.run_agent("--group", group["group"])["members"]
        self.assertEqual(member["key"], "1ba8d5437b138e405468e8d5")
        cwd = self.root / "rtl"
        item, = self.run_agent("--finding", member["id"], "--svlens-cwd", cwd)["findings"]
        self.assertEqual((item["level"], item["review_level"]), ("INFO", "warning"))
        self.assertEqual(item["locations"], {
            "source": {"file": "rtl/top.sv", "line": 11, "column": 34},
            "dest": {"file": "rtl/top.sv", "line": 9, "column": 14},
            "task_context": {"file": "rtl/helper.sv", "line": 6, "column": 32}})
        self.assertEqual(item["evidence"]["task_limit"], row["task_limit"])
        self.assertEqual(item["evidence"]["task_context"], {"target_kind": "register", "cause": "loop_step"})
        self.assertIn("loop_step", item["review"])
        self.assertIn("top.q", item["review"])
        self.assertIn("missing", item["review"])
        self.assertNotIn("--deep-tasks", json.dumps(item))
        self.assertEqual(self.run_agent("--match", item["key"], "--svlens-cwd", cwd)["findings"], [item])

        cdc = {"crossings": [row, *other]}
        finding, = to_sarif(None, cdc, PathMapper(self.root, cwd))["runs"][0]["results"]
        self.assertEqual((finding["ruleId"], finding["level"]), ("CDC/Setup_task", "warning"))
        self.assertEqual(finding["properties"]["category"], "INFO")
        self.assertEqual(finding["properties"]["task_limit"], row["task_limit"])
        self.assertEqual(finding["properties"]["task_context"], item["evidence"]["task_context"])
        self.assertEqual(finding["message"]["text"], item["review"])
        physical = [x["physicalLocation"] for x in finding["locations"] + finding["relatedLocations"]]
        self.assertEqual([(p["artifactLocation"]["uri"], p["region"]) for p in physical], [
            ("rtl/top.sv", {"startLine": 9, "startColumn": 14}),
            ("rtl/top.sv", {"startLine": 11, "startColumn": 34}),
            ("rtl/helper.sv", {"startLine": 6, "startColumn": 32})])
        self.assertEqual(context["file"], "helper.sv")
        summary = to_pr_comment(None, cdc, repo_root=self.root)
        self.assertIn("3 informational CDC crossings", summary)
        self.assertIn("Setup_task", summary)
        self.assertIn("loop_step", summary)
        comment, = to_pr_comments(None, cdc, self.root)
        self.assertEqual((comment["path"], comment["line"]), ("top.sv", 9))
        self.assertIn("loop_step", comment["body"])
        self.assertNotIn("→", comment["body"])

    def test_task_context_outside_repo_never_leaks_as_evidence(self):
        external = str(self.root.parent / "vendor.sv")
        row = self.task_notice(task_context={"target_kind": "argument", "cause": "indexed_write",
                                             "file": external, "line": 5, "column": 9})
        self.write([row], [])
        for fmt, args in (("agent", ("--finding", row["id"])), ("sarif", ())):
            code, out, err = run_main("--cdc", self.cdc, "--format", fmt, "--repo-root", self.root, *args)
            self.assertEqual(code, 0, err)
            self.assertIn("1 finding location(s) are outside", err)
            self.assertNotIn("vendor.sv", out)
            self.assertIn("indexed_write", out)

    def test_task_call_is_the_fallback_when_the_stop_is_unmapped(self):
        row = self.task_notice(dest_file=str(self.root.parent / "vendor.sv"), retry_args=["--deep-tasks"])
        self.baseline([row])
        report = {"crossings": [row]}
        finding, = to_sarif(None, report, self.root)["runs"][0]["results"]
        site, = finding["locations"]
        self.assertEqual(site["physicalLocation"]["region"], {"startLine": 11, "startColumn": 34})
        self.assertNotIn("relatedLocations", finding)
        self.assertNotIn("retry_args", self.run_agent("--finding", row["id"])["findings"][0]["evidence"])
        self.write([dict(row, task_context={"file": "extra.sv", "line": 7})], [])
        self.assertEqual(self.compare()["counts"]["unchanged"], 1)

    def test_task_retry_is_only_for_known_default_budgets(self):
        defaults = (("call_depth", 8, 16), ("forwarding", 128, 512), ("statements", 128, 512),
                    ("expression_depth", 8, 32), ("expressions", 16384, 524288))
        examples = [({"kind": k, "limit": n}, n == default) for k, default, deep in defaults for n in (default, deep)]
        examples.extend(({"kind": k, "signal": "top.s"}, False)
                        for k in ("local_value", "write_value", "argument_order"))
        examples.extend(({"kind": k, "limit": n}, False)
                        for k, n in (("unknown", 8), ("expressions", 9), ("call_depth", "8")))
        for stop, can_retry in examples:
            with self.subTest(stop=stop):
                row = self.task_notice(task_limit=stop, dest=stop.get("signal", "task expansion"),
                                       recommendation="Retry with --deep-tasks.")
                self.write([row], [])
                item, = self.run_agent("--finding", row["id"])["findings"]
                finding, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
                for text in (item["review"], finding["message"]["text"]):
                    self.assertIn(stop["kind"], text)
                    self.assertEqual("--deep-tasks" in text, can_retry)
                for fields in (item["evidence"], finding["properties"]):
                    self.assertEqual(fields.get("retry_args"), ["--deep-tasks"] if can_retry else None)
                    self.assertEqual("--deep-tasks" in json.dumps(fields), can_retry)

    def test_task_changes_follow_only_the_stop_reason_and_target(self):
        context = {"target_kind": "register", "cause": "loop_step", "file": "helper.sv", "line": 6, "column": 32}
        old = self.task_notice(task_context=context)
        self.baseline([old])
        moved = dict(old, id="INFO-SETUP-2", source_line=21, dest_line=19,
                     task_context=dict(context, file="new.sv", line=16, column=14))
        self.write([moved], [])
        self.assertEqual(self.compare()["counts"]["unchanged"], 1)
        for fields in ({"cause": "loop_condition"}, {"target_kind": "local"}):
            self.write([dict(moved, task_context=dict(context, **fields))], [])
            changed, = self.compare()["changes"]
            self.assertEqual(changed["change"], "changed")
            self.assertEqual(changed["before"]["review_level"], "warning")
            self.assertEqual(changed["after"]["task_context"],
                             {"target_kind": "register", "cause": "loop_step", **fields})
            self.assertNotIn("helper.sv", json.dumps(changed))
        base = self.task_notice(task_limit={"kind": "statements", "limit": 128}, dest="task expansion")
        self.baseline([base])
        for limit in ({"kind": "statements", "limit": 512}, {"kind": "forwarding", "limit": 128}):
            self.write([dict(base, task_limit=limit)], [])
            changed, = self.compare()["changes"]
            self.assertEqual(changed["change"], "changed")
            self.assertEqual(changed["after"]["task_limit"], limit)

    def test_cdc_write_sites_use_the_same_paths_as_declarations_without_mutating_rows(self):
        run = self.root / "build"
        source = str(self.root / "rtl" / "src.sv")
        row = dict(self.row, source_file=source, dest_file="gen/capture.sv",
                   source_writes=[dict(file=source, line=19, column=6)],
                   dest_writes=[dict(file="gen/capture.sv", line=30, column=7)])
        original = json.dumps(row)
        detail = report_convert._review_detail(PathMapper(self.root, run), ("cdc", 0, row["id"], "key", row), 12)
        self.assertEqual(json.dumps(row), original)
        for role, filename, line, col in (("source", "rtl/src.sv", 19, 6), ("dest", "build/gen/capture.sv", 30, 7)):
            self.assertEqual(detail["locations"][role]["file"], filename)
            self.assertEqual(detail["evidence"][role + "_writes"], [dict(file=filename, line=line, column=col)])
        self.baseline([self.row])
        self.write([row], [])
        self.assertEqual(self.compare()["counts"]["unchanged"], 1)

    def test_capture_selector_links_to_the_controlling_register(self):
        fields = {"signal": "top.sel", "clock": "ctrl_clk", "edge": "negedge",
                  "receiver_clock": "dst_clk", "receiver_edge": "posedge", "reason": "domain"}
        gate = dict(fields, driver_file="sel.sv", driver_line=8, driver_column=5)
        row = dict(self.row, capture_selector=gate)
        paths = PathMapper(self.root, self.root / "build")
        detail = report_convert._review_detail(paths, ("cdc", 0, row["id"], "key", row), 12)
        self.assertEqual(detail["evidence"]["capture_selector"],
                         dict(fields, driver={"file": "build/sel.sv", "line": 8, "column": 5}))
        alert, = to_sarif(None, {"crossings": [row]}, paths)["runs"][0]["results"]
        for advice in (detail["review"], alert["message"]["text"]):
            for clue in ("top.sel", "negedge ctrl_clk", "posedge dst_clk", "data-hold"):
                self.assertIn(clue, advice.lower())
        link, = alert["relatedLocations"]
        self.assertIn("selector", link["message"]["text"].lower())
        site = link["physicalLocation"]
        self.assertEqual(site["artifactLocation"]["uri"], "build/sel.sv")
        self.assertEqual(site["region"], {"startLine": 8, "startColumn": 5})

    def test_capture_selector_excludes_external_locations_and_unrecognized_fields(self):
        outside = str(self.root.parent / "outside.sv")
        fields = {"signal": "top.en", "clock": "b", "edge": "negedge",
                  "receiver_clock": "b", "receiver_edge": "posedge", "reason": "edge"}
        row = dict(self.row, capture_selector=dict(fields, driver_file=outside, driver_line=9, extra=outside))
        self.write([row], [])
        detail, = self.run_agent("--finding", row["id"])["findings"]
        self.assertEqual(detail["evidence"]["capture_selector"], fields)
        self.assertNotIn("outside.sv", json.dumps(detail))
        result, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        self.assertNotIn("relatedLocations", result)
        for invalid in (None, {}, dict(fields, reason=[]), dict(fields, signal=""), dict(fields, edge="time")):
            self.write([dict(row, capture_selector=invalid)], [])
            self.run_agent("--finding", row["id"], error=True)

    def test_blocking_read_links_the_write_and_its_same_edge_use(self):
        cwd = self.root / "build"
        read = {"signal": "top.tmp", "write_file": str(self.root / "rtl/d.sv"), "write_line": 18, "write_column": 6,
                "read_file": "gen.sv", "read_line": 19, "read_column": 15}
        row = dict(self.row, blocking_read=read)
        original = json.dumps(row)
        detail = report_convert._review_detail(PathMapper(self.root, cwd), ("cdc", 0, row["id"], "key", row), 12)
        self.assertEqual(detail["evidence"]["blocking_read"], {
            "signal": "top.tmp", "write": {"file": "rtl/d.sv", "line": 18, "column": 6},
            "read": {"file": "build/gen.sv", "line": 19, "column": 15}})
        finding, = to_sarif(None, {"crossings": [row]}, PathMapper(self.root, cwd))["runs"][0]["results"]
        for text in (detail["review"], finding["message"]["text"]):
            self.assertIn("top.tmp", text)
            self.assertIn("same edge", text)
            self.assertIn("data-hold", text.lower())
        write, use = finding["relatedLocations"]
        for link, uri, line, col in ((write, "rtl/d.sv", 18, 6), (use, "build/gen.sv", 19, 15)):
            site = link["physicalLocation"]
            self.assertEqual(site["artifactLocation"]["uri"], uri)
            self.assertEqual(site["region"], {"startLine": line, "startColumn": col})
        self.assertEqual(json.dumps(row), original)

    def test_blocking_read_omits_external_or_malformed_sites(self):
        bad = str(self.root.parent / "vendor.sv")
        row = dict(self.row, blocking_read={"signal": "top.tmp", "write_file": bad, "write_line": 18,
                                            "read_file": "here.sv", "read_line": 21, "extra": bad})
        self.write([row], [])
        detail, = self.run_agent("--finding", row["id"])["findings"]
        self.assertNotIn("vendor.sv", json.dumps(detail))
        self.assertEqual(detail["evidence"]["blocking_read"],
                         {"signal": "top.tmp", "read": {"file": "here.sv", "line": 21}})
        sarif, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        self.assertEqual(len(sarif["relatedLocations"]), 1)
        for invalid in (bad, {}, {"signal": None, "read_file": bad}):
            self.write([dict(row, blocking_read=invalid)], [])
            self.run_agent("--finding", row["id"], error=True)

    def test_agent_filters_external_writes_before_clipping_each_endpoint(self):
        outside = dict(file=str(self.root.parent / "vendor.sv"), line=7)
        sites = [dict(file="a.sv", line=n) for n in range(1, 15)]
        self.write([dict(self.row, source_writes=[outside, *sites, outside], dest_writes=[outside])], [])
        code, out, err = run_main("--format", "agent", "--cdc", self.cdc, "--repo-root", self.root,
                                  "--svlens-cwd", self.root / "rtl", "--finding", self.row["id"])
        self.assertEqual(code, 0, err)
        self.assertIn("3 finding location(s) are outside --repo-root", err)
        self.assertNotIn("vendor.sv", out)
        finding, = json.loads(out)["findings"]
        evidence = finding["evidence"]
        self.assertEqual(evidence["source_writes"], [
            dict(file="rtl/a.sv", line=n) for n in (*range(1, 7), *range(9, 15))
        ])
        self.assertEqual((evidence["source_writes_omitted"], evidence["source_writes_outside"]), (4, 2))
        self.assertEqual(evidence["dest_writes"], [])
        self.assertEqual((evidence["dest_writes_omitted"], evidence["dest_writes_outside"]), (1, 1))
        self.assertEqual(self.run_agent("--match", finding["key"], "--svlens-cwd", self.root / "rtl")["findings"],
                         [finding])

    def test_invalid_write_site_collections_cannot_pass_through_as_raw_paths(self):
        for sites in ("/outside/path.sv", [None], {"file": "/outside/path.sv"}):
            with self.subTest(sites=sites):
                self.write([dict(self.row, dest_writes=sites)], [])
                self.run_agent("--finding", self.row["id"], error=True)

    def test_changes_follow_hold_proof_and_keep_the_previous_key(self):
        early = dict(self.row, rule="Ac_cdc15", sync_type="mux_sync", hold_check={"status": "violated"})
        self.baseline([early], [self.issue])
        key = self.run_agent("--finding", early["id"])["findings"][0]["key"]
        held = dict(early, category="INFO", id="INFO-1", rule="Ac_cdc01", hold_check={"status": "proven"})
        self.write([SYNCHRONIZED, held], [])
        review = self.compare()
        self.assertEqual(review["schema"], "svlens.agent.changes.v1")
        self.assertEqual(review["total"], 3)
        self.assertTrue(review["include_info"])
        item, = [r for r in review["changes"] if r["key"] == key]
        self.assertEqual(item["change"], "changed")
        self.assertEqual(item["before"]["hold_check"]["status"], "violated")
        self.assertEqual(item["after"]["hold_check"]["status"], "proven")
        self.assertEqual(item["after"]["pointer"], "/crossings/1")
        self.assertEqual(item["after"]["id"], "INFO-1")
        issue, = [r for r in review["changes"] if r["kind"] == "conn"]
        self.assertEqual(issue["change"], "not_observed")
        self.assertEqual(issue["before"]["recheck_port"], "top.u.data")
        self.assertIsNone(issue["after"])
        self.assertEqual(self.compare("--match", key)["changes"], [item])

    def test_changes_ignore_renumbering_and_paginate_without_pairing_duplicates(self):
        other = dict(self.row, dest="top.other", id="VIOLATION-8")
        self.baseline([self.row, other, dict(other, id="VIOLATION-9")])
        key = self.run_agent("--finding", self.row["id"])["findings"][0]["key"]
        self.write([other, dict(self.row, id="VIOLATION-42", source_line=72),
                    dict(self.row, id="VIOLATION-10", dest="top.more")], [])
        first = self.compare("--max-items", 1)
        self.assertEqual(first["counts"]["unchanged"], 1)
        self.assertEqual(first["counts"]["ambiguous"], 1)
        self.assertEqual(first["next_offset"], 1)
        second = self.compare("--max-items", 1, "--offset", 1)
        self.assertIsNone(second["next_offset"])
        self.assertEqual(first["changes"] + second["changes"], self.compare()["changes"])
        entry, = [r for r in self.compare()["changes"] if r["change"] == "ambiguous"]
        self.assertEqual(entry["before"], {"count": 2})
        self.assertEqual(entry["after"], {"count": 1})
        same, = self.compare("--match", key)["changes"]
        self.assertEqual(same["change"], "unchanged")
        self.assertEqual(same["after"]["id"], "VIOLATION-42")

    def test_changes_do_not_treat_waivers_or_new_constraints_as_repairs(self):
        self.baseline([self.row])
        self.write([dict(self.row, category="WAIVED")], [])
        self.assertEqual(self.compare()["changes"][0]["change"], "not_observed")
        self.cdc.write_text(json.dumps({"crossings": [self.row], "clock_case_analysis": {"top.mode": 0}}))
        result = self.compare()
        self.assertEqual(result["reports"]["cdc"]["changed_constraints"], ["clock_case_analysis"])
        self.assertCountEqual([r["change"] for r in result["changes"]], ["not_observed", "added"])

    def test_changes_skip_original_crossing_number_but_keep_declaration_identity(self):
        decl = {"id": "approved", "original_id": "VIOLATION-1", "original_category": "VIOLATION"}
        row = dict(self.row, category="INFO", declaration=decl)
        self.baseline([row])
        self.write([dict(row, declaration=dict(decl, original_id="VIOLATION-15"))], [])
        self.assertEqual(self.compare()["total"], 0)
        self.write([dict(row, declaration=dict(decl, id="replacement"))], [])
        item, = self.compare()["changes"]
        self.assertEqual(item["after"]["declaration"]["id"], "replacement")

    def test_changes_expose_periodic_verdict_and_scope_even_if_free_clocks_still_fail(self):
        hold = {"status": "violated", "periodic": {"status": "proven"}}
        self.baseline([dict(self.row, hold_check=hold)])
        changed = dict(self.row, hold_check=dict(hold, periodic={"status": "violated"}))
        self.cdc.write_text(json.dumps({"crossings": [changed], "clock_case_analysis": {"top.mode": 1},
                                        "structural": {}, "domains": [{"name": "dst", "period_ns": 7}]}))
        result = self.compare()
        self.assertEqual(result["reports"]["cdc"]["changed_constraints"], ["domains"])
        self.assertTrue(result["reports"]["cdc"]["structural_scope_changed"])
        change, = result["changes"]
        self.assertEqual(change["before"]["hold_check"], hold)
        self.assertEqual(change["after"]["hold_check"], changed["hold_check"])

    def test_changes_check_both_inputs_and_require_consistent_pairs(self):
        self.baseline([self.row])
        for args in [("--before-cdc", self.cdc), ("--before-conn", self.conn)]:
            self.run_agent(*args, error=True)
        self.compare("--finding", self.row["id"], error=True)
        self.compare("--port", "top.a", error=True)
        self.assertEqual(run_main("--cdc", self.cdc, "--before-cdc", self.cdc)[0], 2)
        self.assertEqual(run_main("--format", "agent", "--cdc", self.cdc, "--before-cdc", self.conn)[0], 2)
        (self.root / "old-conn.json").write_text('{"top":"other","issues":[]}')
        self.compare(error=True)
        self.baseline([dict(self.row, category="INFO", hold_check=42)])
        self.write([self.row], [])
        self.compare(error=True)

    def test_changes_compare_bit_sets_without_pairing_rows_by_index(self):
        self.baseline([])
        edge = {"source": "u.a[7:0]", "dest": "top.slot[0].d[1:0]", "kind": "direct", "status": "OK",
                "source_bits": {"low": 2, "high": 3}, "dest_bits": {"low": 0, "high": 1}}
        other = dict(edge, source="u.b[7:0]")
        old = self.root / "old-conn.json"

        def save(path, edges):
            path.write_text(json.dumps({"top": "top", "issues": [], "connections": edges}))

        save(old, [edge, other, edge])
        save(self.conn, [other, edge])
        self.assertEqual(self.compare()["total"], 0)
        save(self.conn, [other, dict(edge, kind="approximate")])
        result = self.compare()
        self.assertEqual(result["counts"]["changed"], 0)
        self.assertEqual(result["reports"]["conn"]["connection_counts"]["changed"], 1)
        item, = result["changes"]
        self.assertEqual(item["port"], "top.slot[0].d")
        self.assertEqual(item["before"]["edges"], [dict(edge, pointer="/connections/0")])
        self.assertEqual(item["after"]["edges"][0]["pointer"], "/connections/1")
        self.assertEqual(item["after"]["edges"][0]["kind"], "approximate")
        save(self.conn, [dict(edge, dest="top.slot[1].d[1:0]")])
        self.assertCountEqual([r["change"] for r in self.compare()["changes"]], ["added", "not_observed"])
        save(self.conn, [{"source": "bad"}])
        self.compare(error=True)

    def test_changes_page_connections_and_bound_the_changed_edge_sample(self):
        self.baseline([], [self.issue])
        edges = [{"source": f"x{i}", "dest": "port"} for i in range(30)]
        self.conn.write_text(json.dumps({"top": "top", "issues": [], "connections": edges}))
        self.assertIsNone(self.compare()["reports"]["conn"]["connection_counts"])
        (self.root / "old-conn.json").write_text(json.dumps({"top": "top", "issues": [self.issue],
                                                            "connections": []}))
        first = self.compare("--max-items", 1)
        self.assertEqual(first["next_offset"], 1)
        self.assertEqual(first["total"], 2)
        item, = self.compare("--max-items", 1, "--offset", 1)["changes"]
        self.assertEqual(item["kind"], "connection")
        self.assertEqual(item["after"]["edges_omitted"] + len(item["after"]["edges"]), 30)
        self.assertIsNone(item["before"])
        issue_key = first["changes"][0]["key"]
        self.assertEqual(self.compare("--match", issue_key)["total"], 1)

    def test_overview_group_and_details(self):
        first = self.run_agent("--max-items", 1)
        self.assertEqual(first["schema"], "svlens.agent.v1")
        self.assertEqual(first["total"], 2)
        self.assertEqual(first["active"], 3)
        self.assertEqual(first["next_offset"], 1)
        group = first["groups"][0]
        self.assertEqual((group["kind"], group["count"]), ("cdc", 2))
        page = self.run_agent("--group", group["group"], "--max-items", 1, "--offset", 1)
        self.assertEqual(page["members"][0]["id"], "VIOLATION-8")
        self.assertIsNone(page["next_offset"])
        self.assertNotIn("WAIVED-1", json.dumps(self.run_agent("--include-info")))
        self.assertEqual(self.run_agent("--include-info")["active"], 4)
        row = self.run_agent("--finding", "VIOLATION-7")["findings"][0]
        self.assertEqual(row["pointer"], "/crossings/0")
        self.assertEqual(row["locations"]["source"], {"file": "src.sv", "line": 8})
        self.assertEqual(row["locations"]["dest"]["line"], 12)
        self.assertEqual(row["evidence"]["hold_check"]["step_limit"]["budget"], 12)
        self.assertEqual(row["evidence"]["capture_conditions"], ["load"])
        self.assertIn("unproven", row["review"].lower())
        self.assertEqual(self.run_agent("--finding", "VIOLATION-7")["constraints"]["clock_case_analysis"],
                         {"top.mode": 1})

    def test_connectivity_recheck_does_not_claim_a_fix(self):
        conn = self.run_agent("--offset", 1)["groups"][0]
        self.assertEqual(conn["kind"], "conn")
        row = self.run_agent("--finding", conn["example_id"])["findings"][0]
        self.assertEqual(row["evidence"]["dest"]["width"], 16)
        self.assertEqual(row["locations"]["issue"]["file"], "top.sv")
        self.assertIn("slice", row["review"].lower())
        self.write([], [dict(self.issue, dest=dict(self.issue["dest"], port="other"))])
        result = self.run_agent("--match", row["key"])
        self.assertEqual(result["findings"], [])
        self.assertEqual(result["match_status"], "not_observed")
        self.assertEqual(result["active"], 1)

    def test_connectivity_binding_locations_keep_the_declaration_and_related_paths(self):
        bindings = {"source_binding": {"file": "top.sv", "line": 10, "column": 11},
                    "dest_binding": {"file": "top.sv", "line": 14, "column": 13}}
        more = [{"source": "top.q", "dest": "top.v.data"}]
        self.write([], [dict(self.issue, **bindings, related_paths=more)])
        item, = self.run_agent("--finding", "conn:0")["findings"]
        self.assertEqual(item["locations"], {"issue": {"file": "top.sv", "line": 4}, **bindings})
        self.assertEqual(item["evidence"]["related_paths"], more)
        self.assertIn("related_paths", item["review"])
        for role, location in bindings.items():
            self.assertEqual(item["evidence"][role], location)
            self.write([], [dict(self.issue, **{role: location})])
            same, = self.run_agent("--match", item["key"])["findings"]
            self.assertEqual(set(same["locations"]), {"issue", role})

    def test_multiple_drivers_guidance_covers_local_wires_and_assignment_sites(self):
        wire = {"severity": "ERROR", "type": "MULTIPLE_DRIVERS", "port": "top.n",
                "driver_overlap": [{"low": 2, "high": 3}]}
        sites = [{"file": "top.sv", "line": 16}, {"file": "top.sv", "line": 17, "port": "top.u.y"}]
        for row in (wire, dict(wire, driver_sites=sites)):
            self.write([], [row])
            item, = self.run_agent("--finding", "conn:0")["findings"]
            self.assertEqual(item["evidence"], row)
            self.assertNotIn("named port", item["review"])
            self.assertIn("assignment", item["review"])
            self.assertIn("output", item["review"])
            self.assertIn("driver_overlap", item["review"])
            self.assertEqual("driver_sites" in item["review"], "driver_sites" in row)

    def test_missing_yaml_expectations_with_different_targets_are_distinct(self):
        issue = {"severity": "ERROR", "type": "EXPECT_MISSING", "port": "expect.top.q"}
        self.write([], [dict(issue, detail="Expected connection not found: top.q -> " + port)
                        for port in ("top.u.a", "top.u.b")])
        row = self.run_agent("--finding", "conn:1")["findings"][0]
        result = self.run_agent("--match", row["key"])
        self.assertEqual([f["id"] for f in result["findings"]], ["conn:1"])

    def test_same_clean_width_can_connect_the_wrong_halfword(self):
        issue = self.run_agent("--finding", "conn:0")["findings"][0]
        self.assertEqual(issue["recheck_port"], "top.u.data")
        for low in (0, 16):
            edge = {"source": "top.q[31:0]", "dest": "top.u.data[15:0]", "kind": "direct",
                    "source_bits": {"low": low, "high": low + 15}, "dest_bits": {"low": 0, "high": 15},
                    "status": "OK"}
            self.conn.write_text(json.dumps({"issues": [], "top": "top", "connections": [edge]}))
            self.assertEqual(self.run_agent("--match", issue["key"])["match_status"], "not_observed")
            result = self.run_agent("--port", issue["recheck_port"])
            self.assertEqual(result["match_status"], "observed")
            self.assertEqual(result["connections"], [dict(edge, pointer="/connections/0")])
            self.assertIn("source_bits", result["review"])
            self.assertEqual(self.run_agent("--port", "top.q")["connections"], result["connections"])

    def test_port_preserves_instance_indices_approximation_and_page_offsets(self):
        edge = {"source": "top.g[1].q", "dest": "top.a[3:0]", "kind": "approximate", "status": "OK"}
        self.conn.write_text(json.dumps({"issues": [], "connections": [
            edge, dict(edge, source="top.g[1].q2"), dict(edge, dest="top.b")]}))
        result = self.run_agent("--port", "top.g[1].q", "--max-items", 1)
        self.assertEqual((result["total"], result["next_offset"]), (2, 1))
        self.assertEqual(result["connections"][0]["kind"], "approximate")
        self.assertNotIn("source_bits", result["connections"][0])
        self.assertEqual(self.run_agent("--port", "top.g[1].q", "--offset", 1)["connections"][0]["pointer"],
                         "/connections/2")
        self.assertEqual(self.run_agent("--port", "top.g.q")["match_status"], "not_observed")
        self.assertEqual(self.run_agent("--port", "top.a[3:0]")["total"], 2)

    def test_port_rejects_missing_or_malformed_connections(self):
        self.run_agent("--port", "top.u.data", error=True)
        self.run_agent("--port", "", error=True)
        self.assertEqual(run_main("--format", "agent", "--cdc", self.cdc, "--port", "top.q")[0], 2)
        self.assertEqual(run_main("--conn", self.conn, "--port", "top.q")[0], 2)
        self.conn.write_text(json.dumps({"issues": [], "connections": [{"dest": "top.u.data"}]}))
        self.run_agent("--port", "top.u.data", error=True)

    def test_match_survives_number_and_category_change(self):
        delivery = dict(self.row, rule="Data_delivery",
                        delivery_check={"name": "word", "status": "violated", "failure": "mismatch",
                                        "clock_model": "periodic", "trace": [{"accept": True}] +
                                        [{}] * 40 + [{"expected": "1", "received": "0"}]})
        self.write([delivery], [])
        row = self.run_agent("--finding", delivery["id"])["findings"][0]
        check = row["evidence"]["delivery_check"]
        self.assertEqual(check["trace"][-1]["received"], "0")
        self.assertTrue(check["trace"][0]["accept"])
        self.assertGreater(check["trace_omitted"], 0)
        check = {"name": "word", "clock_model": "periodic", "status": "proven"}
        updated = dict(delivery, id="INFO-17", category="INFO", delivery_check=check)
        self.write([updated, dict(updated, id="INFO-18", delivery_check=dict(check, name="other")),
                    dict(updated, id="INFO-19", delivery_check=dict(check, take="other"))], [])
        result = self.run_agent("--match", row["key"], "--include-info")
        self.assertEqual(result["match_status"], "observed")
        self.assertEqual([f["id"] for f in result["findings"]], ["INFO-17"])
        self.assertEqual(result["findings"][0]["evidence"]["delivery_check"]["status"], "proven")

    def test_recheck_requires_the_same_clock_case_reset_and_port_model(self):
        key = self.run_agent("--finding", "VIOLATION-7")["findings"][0]["key"]
        for field, value in [("clock_case_analysis", {"top.mode": 0}),
                             ("sgdc_port_clocks", {"top.allow": "dst"}),
                             ("sgdc_reset_declarations", {"top.rst": {"active": 0, "synchronous": False}})]:
            self.write([self.row], [])
            report = json.loads(self.cdc.read_text())
            report[field] = value
            self.cdc.write_text(json.dumps(report))
            self.assertEqual(self.run_agent("--match", key)["match_status"], "not_observed")

    def test_model_exclusion_is_distinct_from_a_proven_transfer(self):
        initial = dict(self.row, id="INFO-1", rule="Ac_cdc01", category="INFO",
                       hold_check={"status": "proven", "path_exclusion": "no_bit_path"})
        self.baseline([initial])
        after = dict(initial, hold_check={"status": "proven", "path_exclusion": "control_simplified"})
        self.write([after], [])
        finding, = self.run_agent("--finding", initial["id"], "--include-info")["findings"]
        self.assertEqual(finding["evidence"]["hold_check"], after["hold_check"])
        self.assertNotIn("Data-hold is proven", finding["review"])
        self.assertIn("path", finding["review"])
        self.assertIn("synthesis", finding["review"])
        change, = self.compare()["changes"]
        for key, row in (("before", initial), ("after", after)):
            self.assertEqual(change[key]["hold_check"], row["hold_check"])

    def test_arrival_probe_distinguishes_a_trigger_a_condition_and_missing_evidence(self):
        probe = {"trigger": "top.t", "dest_bit": "top.q", "expression": "((top.p & @1) | (top.p & ~@2))",
                 "order": [2, 1], "d": "101", "fixed_inputs": [{"signal": "top.p", "value": 1}]}
        for role, source in (("condition", "top.p"), ("trigger", "top.t")):
            pulse: dict = dict(probe, role=role, source_bit=source)
            if role == "condition":
                pulse["flipped_d"] = "111"
                pulse["expression"] = "~top.p | (@1 | ~@2)"
            hold = {"status": "unproven", "settled_data_independent": True, "trace": []}
            row = dict(self.row, source=source, dest="top.q", hold_check=hold)
            self.baseline([row])
            self.write([row], [])
            legacy, = self.run_agent("--finding", self.row["id"])["findings"]
            self.assertIn("settled D", legacy["review"])
            self.assertNotIn("pulse at", legacy["review"])
            hold["arrival_probe"] = pulse
            self.write([row], [])
            agent, = self.run_agent("--finding", self.row["id"])["findings"]
            alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
            for text in (agent["review"], alert["message"]["text"]):
                for fragment in ("unproven", "settled D", "top.t", "@2", "@1", "101", "synthesized"):
                    self.assertIn(fragment, text)
                self.assertNotIn("search limits", text)
                self.assertNotIn("counterexample", text)
                self.assertEqual("111" in text, role == "condition")
            self.assertEqual(agent["evidence"]["hold_check"]["arrival_probe"], pulse)
            change, = self.compare()["changes"]
            self.assertEqual(change["after"]["hold_check"]["arrival_probe"]["role"], role)
            self.baseline([row])
            pulse["order"] = [1, 2]
            self.write([row], [])
            self.assertTrue(self.compare()["changes"])

    def test_divider_replay_reaches_agent_sarif_and_comparison(self):
        meta = {"side": "destination", "generated_clock": "top.div", "generated_event": "posedge",
                "parent_clock": "top.io", "parent_event": "negedge", "reset": "top.rst_n", "reset_active": 0,
                "folded_gates": 1, "state_bits": 1,
                "ticks": [{"step": 1, "parent_edges": 1}, {"step": 3, "parent_edges": 2}]}
        held = {"status": "violated", "divider_replay": meta, "trace": ["first", "change", "capture"]}
        row = dict(self.row, hold_check=held)
        self.write([row], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        for text in (finding["review"], alert["message"]["text"]):
            for fragment in ("under free clocks", "negedge top.io", "posedge top.div", "top.rst_n=0",
                             "3 parent edges", "may pause", "fixed"):
                self.assertIn(fragment, text)
        self.assertEqual(finding["evidence"]["hold_check"], held)
        self.baseline([row])
        held["vcd"] = "other/run.vcd"
        self.write([row], [])
        self.assertFalse(self.compare()["changes"])
        for key, value in (("reset_active", 1), ("parent_event", "posedge"),
                           ("ticks", [{"step": 3, "parent_edges": 1}])):
            variant = dict(held, divider_replay={**meta, key: value})
            self.write([dict(row, hold_check=variant)], [])
            change, = self.compare()["changes"]
            self.assertEqual(change["after"]["hold_check"]["divider_replay"][key], value)

    def test_divider_replay_identifies_the_last_local_reset_edge(self):
        release = {"register": "top.sync2", "active": 0, "parent_edge": 2}
        replay = {"generated_clock": "top.div", "generated_event": "posedge", "release": release,
                  "parent_clock": "top.p", "parent_event": "posedge", "reset": "top.rst_n", "reset_active": 0,
                  "ticks": [{"step": 2, "parent_edges": 3}]}
        held = {"status": "violated", "divider_replay": replay, "trace": ["change", "capture"]}
        row = dict(self.row, hold_check=held)
        self.write([row], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        for text in (finding["review"], alert["message"]["text"]):
            self.assertIn("top.sync2=0", text)
            self.assertIn("after parent edge 2", text)
            self.assertIn("3 parent edges", text)
        self.baseline([row])
        release["parent_edge"] = 1
        self.write([row], [])
        change, = self.compare()["changes"]
        self.assertEqual(change["before"]["hold_check"]["divider_replay"]["release"]["parent_edge"], 2)

    def test_divider_replay_disambiguates_a_depth_stop_and_a_clock_constraint(self):
        replay = {"kind": "internal_clock", "driver_register": "top.div", "driver_clock": "top.io_clk",
                  "driver_event": "negedge", "candidate_rounds": 4}
        for blocker, message in (("related_parent", "SGDC"), ("parent_depth", "--data-hold-depth"),
                                 ("control_reasserted", "asserted again"),
                                 ("stationary_driver", "stopped changing")):
            stop: dict = dict(replay, blocker=blocker)
            if blocker != "related_parent":
                stop.update(failed_step=4, parent_edges=5)
            held = {"status": "unproven", "trace": [], "clock_replay": stop}
            row = dict(self.row, hold_check=held)
            self.write([row], [])
            finding, = self.run_agent("--finding", self.row["id"])["findings"]
            alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
            for text in (finding["review"], alert["message"]["text"]):
                self.assertIn(message, text)
                self.assertIn("top.div", text)
                if blocker != "related_parent":
                    self.assertIn("step 4", text)
                    self.assertIn("5 parent edges", text)
                if blocker != "parent_depth":
                    self.assertNotIn("--data-hold-depth", text)
            self.baseline([row])
            stop["blocker"] = "other"
            self.write([row], [])
            change, = self.compare()["changes"]
            self.assertEqual(change["before"]["hold_check"]["clock_replay"]["blocker"], blocker)

    def test_divider_cycle_advice_tracks_only_a_confirmed_period(self):
        cycle = {"start": 0, "period": 3, "state_bits": 4, "reset": "top.rst_n", "reset_active": 0}
        stop = {"kind": "internal_clock", "driver_register": "top.div", "driver_clock": "top.p",
                "driver_event": "posedge", "candidate_rounds": 4, "blocker": "cycle_without_edge",
                "failed_step": 2, "parent_edges": 3, "cycle": cycle}
        row = dict(self.row, hold_check={"status": "unproven", "trace": [], "clock_replay": stop})
        self.write([row], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        for text in (finding["review"], alert["message"]["text"]):
            for hint in ("unproven", "step 2", "top.rst_n=0", "parent edge 0", "every 3 parent edges",
                         "4 divider bits", "without the required edge"):
                self.assertIn(hint, text)
            self.assertNotIn("--data-hold-depth", text)
        self.baseline([row])
        stop["candidate_rounds"] = 7
        self.write([row], [])
        self.assertFalse(self.compare()["changes"])
        cycle["period"] = 5
        self.write([row], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        self.assertNotIn("every 5 parent edges", finding["review"])
        stop["parent_edges"] = 5
        self.write([row], [])
        change, = self.compare()["changes"]
        self.assertEqual(change["before"]["hold_check"]["clock_replay"]["cycle"]["period"], 3)
        self.assertEqual(change["after"]["hold_check"]["clock_replay"]["cycle"]["period"], 5)

    def test_clock_replay_suggests_the_missing_control_and_tracks_only_real_dependency_changes(self):
        dependencies = [
            {"role": "other_clock", "signal": "top.aon", "event": "negedge"},
            {"role": "async_control", "signal": "top.release", "register": "top.release",
             "event": "posedge", "clock": "top.raw"},
            {"role": "next_state", "signal": "top.cfg[0]", "register": "top.cfg"},
        ]
        stop = {"kind": "internal_clock", "driver_register": "top.div", "driver_inputs": dependencies,
                "blocker": "additional_clocks", "driver_inputs_incomplete": True}
        row = dict(self.row, hold_check={"status": "unproven", "clock_replay": stop, "trace": []})
        self.write([row], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        for text in (finding["review"], alert["message"]["text"]):
            for hint in ("negedge top.aon", "top.release", "top.cfg[0]", "partial"):
                self.assertIn(hint, text)
            self.assertNotIn("--data-hold-depth", text)
        self.baseline([row])
        dependencies.reverse()
        self.write([row], [])
        self.assertFalse(self.compare()["changes"])
        dependencies[0]["signal"] = "top.cfg[1]"
        self.write([row], [])
        change, = self.compare()["changes"]
        self.assertIn("top.cfg[1]", json.dumps(change["after"]))
        dependencies[0]["signal"] = "top.cfg[0]"
        del stop["driver_inputs_incomplete"]
        self.write([row], [])
        self.assertEqual(len(self.compare()["changes"]), 1)

    def test_unreplayed_clock_is_not_a_request_for_more_search_steps(self):
        replay = {"kind": "internal_clock", "clock": "top.gclk", "register": "top.sample",
                  "driver_register": "top.div", "driver_clock": "top.io_clk", "driver_event": "negedge",
                  "folded_gates": 2, "candidate_rounds": 17}
        held = {"status": "unproven", "trace": [], "clock_replay": replay}
        row = dict(self.row, hold_check=held)
        self.write([row], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
        for text in (finding["review"], alert["message"]["text"]):
            self.assertIn("Data-hold is unproven", text)
            self.assertIn("top.div", text)
            self.assertIn("negedge top.io_clk", text)
            self.assertIn("structural VIOLATION", text)
            self.assertNotIn("Inspect search limits", text)
        self.assertEqual(finding["evidence"]["hold_check"], held)
        self.baseline([row])
        replay["candidate_rounds"] += 1
        self.write([row], [])
        self.assertFalse(self.compare()["changes"])
        replay["driver_clock"] = "top.aux_clk"
        self.write([row], [])
        change, = self.compare()["changes"]
        self.assertEqual(change["before"]["hold_check"]["clock_replay"]["driver_clock"], "top.io_clk")
        self.assertEqual(change["after"]["hold_check"]["clock_replay"]["driver_clock"], "top.aux_clk")

    def test_review_preserves_the_scope_of_a_proof(self):
        interval = {"status": "proven", "proof_kind": "capture_interval"}
        self.baseline([dict(self.row, hold_check=interval)])
        for kind, advice in (("receiver_invariant", "receiver"), ("lane_invariant", "listed bits"),
                             ("mode_masked", "mode"), ("future_proof", "scope")):
            with self.subTest(kind=kind):
                proof = {"status": "proven", "proof_kind": kind}
                self.write([dict(self.row, hold_check=proof)], [])
                finding, = self.run_agent("--finding", self.row["id"])["findings"]
                self.assertNotIn("Data-hold is proven", finding["review"])
                self.assertIn(advice, finding["review"].lower())
                self.assertIn("structural", finding["review"])
                change, = self.compare()["changes"]
                self.assertEqual(change["before"]["hold_check"], interval)
                self.assertEqual(change["after"]["hold_check"], proof)

    def test_review_tracks_changes_to_the_proven_bits_only(self):
        def crossing(bit, label):
            return dict(self.row, hold_check={"status": "proven", "proof_kind": "lane_invariant",
                                              "invariant_bits": [bit], "proof_label": label})

        self.baseline([crossing("q[1]", "Old wording")])
        self.write([crossing("q[1]", "New wording")], [])
        self.assertFalse(self.compare()["changes"])
        self.write([crossing("q[0]", "New wording")], [])
        change, = self.compare()["changes"]
        self.assertEqual(change["before"]["hold_check"]["invariant_bits"], ["q[1]"])
        self.assertEqual(change["after"]["hold_check"]["invariant_bits"], ["q[0]"])

    def test_older_sender_invariant_is_not_a_timed_proof(self):
        proof = {"status": "proven", "reset_invariant": True}
        self.write([dict(self.row, hold_check=proof)], [])
        finding, = self.run_agent("--finding", self.row["id"])["findings"]
        self.assertNotIn("Data-hold is proven", finding["review"])
        self.assertIn("reset", finding["review"].lower())

    def test_proven_data_hold_preserves_unsettled_enable_and_external_contract(self):
        hold = {"status": "proven", "unsettled_inputs": ["top.allow"]}
        report = {"crossings": [dict(self.row, hold_check=hold)], "sgdc_port_clocks": {"top.allow": "src"}}
        self.cdc.write_text(json.dumps(report))
        result = self.run_agent("--finding", self.row["id"])
        row, = result["findings"]
        self.assertEqual(result["constraints"]["sgdc_port_clocks"], {"top.allow": "src"})
        self.assertEqual(row["evidence"]["hold_check"], hold)
        self.assertIn("launch clock", row["review"])
        self.assertIn("--extended-checks", row["review"])
        report["sgdc_port_clocks"] = {"top.allow": "dst"}
        self.cdc.write_text(json.dumps(report))
        self.assertEqual(self.run_agent("--match", row["key"])["match_status"], "not_observed")

    def test_declared_data_hold_witness_stays_visible_with_its_original_category(self):
        declaration = dict(id="ASSUME-1", kind="protocol-assumed", original_category="VIOLATION")
        for status in ("violated", "conditional"):
            hold = {"status": status, "trace": ["capture"]}
            item = dict(SYNCHRONIZED, id="INFO-2", declaration=declaration, hold_check=hold)
            rows = [SYNCHRONIZED, item, dict(item, category="WAIVED", id="WAIVED-1")]
            self.write(rows, [])
            summary = self.run_agent()
            self.assertEqual(summary["counts"], {"INFO": 1})
            group, = summary["groups"]
            self.assertEqual((group["level"], group["review_level"]), ("INFO", "warning"))
            members = self.run_agent("--group", group["group"], "--include-info")["members"]
            self.assertEqual([r["id"] for r in members], ["INFO-2"])
            finding, = self.run_agent("--finding", "INFO-2")["findings"]
            self.assertEqual((finding["level"], finding["review_level"]), ("INFO", "warning"))
            self.assertEqual(finding["evidence"]["declaration"], declaration)
            cdc = {"crossings": rows}
            result, = to_sarif(None, cdc, self.root)["runs"][0]["results"]
            self.assertEqual((result["level"], result["properties"]["category"]), ("warning", "INFO"))
            summary = to_pr_comment(None, cdc, repo_root=self.root)
            self.assertIn("1 informational CDC crossing", summary)
            comment, = to_pr_comments(None, cdc, self.root)
            for text in (result["message"]["text"], finding["review"], summary, comment["body"]):
                self.assertIn("ASSUME-1", text)
                self.assertIn("warning", text.lower())
                self.assertIn(status, text)
                self.assertIn("startup" if status == "conditional" else "free clock", text)
                self.assertNotIn("no action required", text)

    def test_free_clock_violation_keeps_periodic_result_separate(self):
        for status in ("proven", "violated", "unproven", "unsupported"):
            hold = dict(status="violated", periodic={"status": status})
            row = dict(self.row, hold_check=hold, recommendation="Use --declare to downgrade this finding.")
            self.write([row], [])
            agent, = self.run_agent("--finding", row["id"])["findings"]
            alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
            self.assertEqual(alert["level"], "error")
            for text in (agent["review"], alert["message"]["text"]):
                self.assertIn("violated under free clocks", text)
                self.assertIn(f"Periodic data-hold is {status}", text)
                self.assertIn("capture", text)
                self.assertNotIn("--declare", text)

    def test_structural_warning_is_independent_of_data_hold_result(self):
        for status in ("proven", "unproven"):
            row = dict(self.row, hold_check={"status": status})
            self.write([row], [])
            item, = self.run_agent("--finding", row["id"])["findings"]
            alert, = to_sarif(None, {"crossings": [row]}, self.root)["runs"][0]["results"]
            for text in (item["review"], alert["message"]["text"]):
                self.assertIn(f"Data-hold is {status}", text)
                self.assertIn("structural VIOLATION", text)
                self.assertNotIn("no action required", text)
            self.write([dict(row, category="INFO", declaration={"id": "D"})], [])
            self.assertEqual(self.run_agent()["active"], int(status == "unproven"))

    def test_declared_unproven_is_a_warning_separate_from_witnesses(self):
        ordinary = dict(SYNCHRONIZED, hold_check={"status": "unproven", "trace": []})
        pending = dict(ordinary, id="INFO-2", declaration={"id": "EXT"})
        rows = [pending, ordinary, dict(pending, id="WAIVED-1", category="WAIVED"),
                dict(ordinary, id="INFO-3", declaration={})]
        self.write(rows, [])
        finding, = self.run_agent("--finding", "INFO-2")["findings"]
        self.assertEqual((finding["level"], finding["review_level"]), ("INFO", "warning"))
        self.assertEqual(self.run_agent()["counts"], {"INFO": 1})
        previous, = self.run_agent("--finding", ordinary["id"], "--include-info")["findings"]
        self.assertEqual(finding["key"], previous["key"])
        self.assertNotIn("review_level", previous)
        cdc = {"crossings": rows}
        alert, = to_sarif(None, cdc, self.root)["runs"][0]["results"]
        self.assertEqual((alert["level"], alert["properties"]["category"]), ("warning", "INFO"))
        summary = to_pr_comment(None, cdc, repo_root=self.root)
        self.assertIn("2 informational CDC crossings", summary)
        comment, = to_pr_comments(None, cdc, self.root)
        for text in (alert["message"]["text"], finding["review"], summary, comment["body"]):
            self.assertIn("EXT", text)
            self.assertIn("warning", text.lower())
            self.assertIn("unproven", text)
            self.assertNotIn("counterexample", text)
        witness = dict(pending, id="INFO-4", dest="top.other", hold_check={"status": "violated"})
        self.write([pending, witness, ordinary], [])
        groups = self.run_agent()["groups"]
        self.assertCountEqual([g["hold_status"] for g in groups], ["unproven", "violated"])
        for group in groups:
            member, = self.run_agent("--group", group["group"], "--include-info")["members"]
            self.assertEqual(member["id"], group["example_id"])

    def test_declaration_alone_is_not_structural_evidence(self):
        row = dict(SYNCHRONIZED, declaration=dict(id="DECL-2", kind="quasi-static"))
        self.write([row], [])
        item, = self.run_agent("--finding", row["id"], "--include-info")["findings"]
        alert, = to_sarif(None, {"crossings": [row]}, self.root, include_info=True)["runs"][0]["results"]
        for text in (item["review"], alert["message"]["text"]):
            self.assertIn("DECL-2", text)
            self.assertIn("assumption", text)
            self.assertNotIn("no action required", text)

    def test_delivery_proof_is_not_a_progress_guarantee(self):
        row = dict(self.row, rule="Data_delivery", delivery_check={"status": "proven"})
        self.write([row], [])
        advice = self.run_agent("--finding", row["id"])["findings"][0]["review"]
        self.assertIn("progress", advice)

    def test_progress_recheck_preserves_both_ends_and_requires_the_same_contract(self):
        contract = {"name": "word", "clock_model": "free", "accept": "top.accept", "take": "top.take",
                    "progress_allow": "top.allow", "progress_source_edges": 4, "progress_dest_edges": 6}
        trace = [{"edge": "S", "accept": True, "sent": "10"}] + [{"edge": "D"}] * 20 + [
            {"edge": "S"}] * 4 + [{"edge": "D", "expected": "10", "take": False}]
        failure = dict(contract, status="violated", failure="deadline", trace=trace)
        progress = dict(SYNCHRONIZED, id="VIOLATION-1", category="VIOLATION", rule="Data_progress",
                        progress_check=failure)
        self.write([progress], [])
        row, = self.run_agent("--finding", progress["id"])["findings"]
        evidence = row["evidence"]["progress_check"]
        self.assertEqual(evidence["trace"], trace[:6] + trace[-6:])
        self.assertEqual(evidence["trace_omitted"], len(trace) - 12)
        for term in ("deadline", "permission", "clock", "take"):
            self.assertIn(term, row["review"].lower())
        passed = dict(contract, status="proven")
        changes = [{"progress_allow": "top.other"}, {"progress_source_edges": 3}, {"progress_dest_edges": 7},
                   {"take": "top.other_take"}, {"clock_model": "periodic"}]
        self.write([dict(progress, id=f"INFO-{i}", category="INFO", progress_check=dict(passed, **update))
                    for i, update in enumerate([{}, *changes])], [])
        match, = self.run_agent("--match", row["key"], "--include-info")["findings"]
        self.assertEqual(match["id"], "INFO-0")
        self.assertIn("delivery", match["review"].lower())

    def test_progress_rejects_invalid_bindings(self):
        check = {"progress_allow": "top.allow", "progress_source_edges": 4, "progress_dest_edges": 6}
        for bad in (None, [], {}, dict(check, progress_allow=""), dict(check, progress_source_edges=True),
                    dict(check, progress_dest_edges=0), dict(check, progress_dest_edges="6"),
                    dict(check, progress_source_edges=2**32)):
            with self.subTest(bad=bad):
                self.write([dict(self.row, rule="Data_progress", progress_check=bad)], [])
                self.run_agent(error=True)
        self.write([dict(self.row, rule="Data_progress")], [])
        self.run_agent(error=True)
        self.write([dict(self.row, rule="Data_delivery", progress_check=check)], [])
        self.run_agent(error=True)
        self.write([dict(self.row, rule="Data_progress", delivery_check={}, progress_check=check)], [])
        self.run_agent(error=True)

    def test_liveness_recheck_keeps_distinct_witnesses_and_original_loop_index(self):
        deadline = [{"edge": "S", "sent": "10"}] + [{"edge": "D"}] * 20
        check = {"progress_allow": "top.allow", "progress_source_edges": 4, "progress_dest_edges": 6,
                 "status": "violated", "failure": "deadline", "trace": deadline}
        row = dict(SYNCHRONIZED, rule="Data_progress", category="VIOLATION", progress_check=check)
        self.write([row], [])
        old, = self.run_agent("--finding", row["id"])["findings"]
        witness = [{"edge": "S", "sent": "01", "accept": True}] + [{"edge": "D"}, {"edge": "S"}] * 17
        live = {"status": "violated", "classification": "starvation", "reason": "Take can be delayed.",
                "loop_start": 17, "trace": witness}
        self.write([dict(row, progress_check=dict(check, liveness=live))], [])
        match, = self.run_agent("--match", old["key"])["findings"]
        result = match["evidence"]["progress_check"]
        self.assertEqual(result["trace"], deadline[:6] + deadline[-6:])
        self.assertEqual(result["trace_omitted"], len(deadline) - 12)
        self.assertEqual(result["liveness"], dict(live, trace=witness[:6] + witness[-6:],
                                                  trace_omitted=len(witness) - 12))
        for term in ("fair", "recovery", "zero-based", "full", "liveness.trace", "deadline"):
            self.assertIn(term, match["review"].lower())

    def test_liveness_advice_keeps_the_deadline_outcome(self):
        check = {"progress_allow": "top.allow", "progress_source_edges": 4, "progress_dest_edges": 6,
                 "status": "violated", "failure": "deadline"}
        for live, hint in (({"status": "proven", "classification": "eventual"}, "eventually"),
                           ({"status": "violated", "classification": "blocked",
                             "trace": [{"edge": "S", "accept": True}]}, "cannot"),
                           ({"status": "unproven"}, "unproven")):
            with self.subTest(live=live):
                row = dict(SYNCHRONIZED, rule="Data_progress", category="VIOLATION",
                           progress_check=dict(check, liveness=dict(live, reason="Details")))
                self.write([row], [])
                advice = self.run_agent("--finding", row["id"])["findings"][0]["review"].lower()
                for term in (hint, "deadline", "permission", "clock", "delivery"):
                    self.assertIn(term, advice)
                self.assertIn("no take", advice)
        check.pop("failure")
        check.update(status="proven", liveness={"status": "proven", "classification": "eventual"})
        self.write([dict(SYNCHRONIZED, rule="Data_progress", progress_check=check)], [])
        row, = self.run_agent("--finding", SYNCHRONIZED["id"], "--include-info")["findings"]
        self.assertIn("deadline holds", row["review"])

    def test_invalid_liveness_metadata_cannot_claim_a_result(self):
        check = {"progress_allow": "top.allow", "progress_source_edges": 4, "progress_dest_edges": 6,
                 "status": "violated", "failure": "deadline"}
        prefix = [{"edge": "S", "accept": True}]
        live = {"status": "violated", "classification": "starvation", "trace": prefix + [{"edge": "D"}]}
        for bad in ([], live, dict(live, loop_start=0), dict(live, status="proven"),
                    dict(live, trace="step"), dict(live, loop_start=-1),
                    dict(live, loop_start=True), dict(live, loop_start=1),
                    dict(live, loop_start=1, trace=prefix + [{"edge": "S"}, {"edge": "D", "take": True}]),
                    dict(live, classification="blocked", trace=[]),
                    dict(live, classification="eventual", status="proven")):
            with self.subTest(bad=bad):
                self.write([dict(self.row, rule="Data_progress", progress_check=dict(check, liveness=bad))], [])
                self.run_agent(error=True)
        check.update(status="proven", liveness={"classification": "eventual", "status": "proven"})
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        self.run_agent(error=True)
        check.pop("failure")
        check["liveness"] = {"classification": "blocked", "status": "violated", "trace": prefix}
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        self.run_agent(error=True)

    @staticmethod
    def starvation_check() -> dict:
        source = {"edge": "S", "take": False, "inputs": {"top.allow": 1, "top.msg[0]": 0}}
        dest = dict(source, edge="D")
        live = {"status": "violated", "classification": "starvation", "loop_start": 1,
                "trace": [dict(source, accept=True), source, dest]}
        return {"progress_allow": "top.allow", "progress_source_edges": 4, "progress_dest_edges": 6,
                "clock_model": "free", "status": "violated", "failure": "deadline", "liveness": live}

    def test_recovery_inputs_replay_at_the_same_edge_and_keep_the_key(self):
        check = self.starvation_check()
        live = check["liveness"]
        live["trace"][1:] *= 8
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        previous, = self.run_agent("--finding", self.row["id"])["findings"]
        take = dict(live["trace"][-1], take=True, inputs={"top.allow": 1, "top.msg[0]": 1})
        path = live["trace"][1:-1] + [take]
        live["recovery"] = {"trace": path, "changed_inputs": {"top.msg[0]": 1}}
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        match, = self.run_agent("--match", previous["key"])["findings"]
        result = match["evidence"]["progress_check"]["liveness"]
        self.assertEqual(result["trace_omitted"], 5)
        self.assertEqual(result["recovery"], dict(live["recovery"], trace=path[:6] + path[-6:], trace_omitted=4))
        for term in ("recovery.trace", "loop_start", "16", "top.msg[0]=1", "deadline"):
            self.assertIn(term, match["review"])

    def test_recovery_without_an_input_delta_or_with_a_limit(self):
        check = self.starvation_check()
        live = check["liveness"]
        take = dict(live["trace"][-1], take=True)
        for recovery, term in (({"trace": [take]}, "edge order"),
                               ({"trace": [], "reason": "Depth limit."}, "recovery.reason")):
            with self.subTest(recovery=recovery):
                live["recovery"] = recovery
                self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
                match, = self.run_agent("--finding", self.row["id"])["findings"]
                self.assertIn(term, match["review"])
                self.assertNotIn("top.msg[0]=", match["review"])
                self.assertEqual(match["evidence"]["progress_check"]["liveness"]["recovery"], recovery)

    def test_a_recovery_take_can_still_capture_the_wrong_word(self):
        check = self.starvation_check()
        live = check["liveness"]
        take = dict(live["trace"][-1], take=True, expected="00", received="11")
        live["recovery"] = {"trace": [take]}
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        match, = self.run_agent("--finding", self.row["id"])["findings"]
        self.assertIn("mismatch", match["review"])
        self.assertIn("Data_delivery", match["review"])

    def test_inconsistent_recovery_cannot_guide_an_edit(self):
        check = self.starvation_check()
        live = check["liveness"]
        source, dest = live["trace"][1:]
        take = dict(dest, take=True, inputs={"top.allow": 1, "top.msg[0]": 1})
        direct = {"trace": [source, take], "changed_inputs": {"top.msg[0]": 1}}
        for bad in (None, {}, {"trace": []}, {"trace": [take], "reason": "limit"},
                    {"trace": [dest]}, {"trace": [dict(take, edge="S")]}, {"trace": [take, take]},
                    {"trace": [dict(take, inputs={"top.allow": 0, "top.msg[0]": 1})]},
                    dict(direct, trace=[take]), dict(direct, trace=[source, dest, source, take]),
                    dict(direct, trace=[dict(source, inputs=take["inputs"]), take]),
                    dict(direct, changed_inputs={}), dict(direct, changed_inputs={"top.msg[0]": 0}),
                    dict(direct, changed_inputs={"top.msg[0]": True})):
            with self.subTest(bad=bad):
                live["recovery"] = bad
                self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
                self.run_agent(error=True)
        check["clock_model"] = "periodic"
        live["recovery"] = {"trace": [take]}
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        self.run_agent(error=True)
        check.update(reset="top.rst_n", reset_active=0)
        for step in live["trace"]:
            step["inputs"]["top.rst_n"] = 1
        reset_take = dict(take, inputs={"top.allow": 1, "top.msg[0]": 1, "top.rst_n": 0})
        live["recovery"] = {"trace": [source, reset_take]}
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        self.run_agent(error=True)
        live.update(classification="blocked", recovery={"trace": [], "reason": "limit"})
        live.pop("loop_start")
        self.write([dict(self.row, rule="Data_progress", progress_check=check)], [])
        self.run_agent(error=True)

    @staticmethod
    def return_check() -> dict:
        source = {"edge": "S", "take": False, "ready": False, "inputs": {"top.allow": 0, "top.gate": 0}}
        dest = dict(source, edge="D")
        return {"return_ready": "top.ready", "take": "top.take", "clock_model": "periodic",
                "status": "violated", "classification": "starvation", "loop_start": 1,
                "trace": [dict(dest, take=True), dest, source]}

    def test_return_recheck_follows_the_same_readiness_binding(self):
        check = self.return_check()
        check.update(classification="blocked", trace=check["trace"][:1])
        check.pop("loop_start")
        row = dict(self.row, rule="Data_return", return_check=check)
        self.write([row], [])
        old, = self.run_agent("--finding", row["id"])["findings"]
        for term in ("take", "ready", "acknowledgment", "source"):
            self.assertIn(term, old["review"].lower())
        passed = dict(check, status="proven", classification="eventual", trace=[])
        self.write([dict(row, category="INFO", id=f"INFO-{i}", return_check=dict(passed, **change))
                    for i, change in enumerate([{}, {"return_ready": "top.other"}, {"take": "top.other"},
                                                {"clock_model": "free"}])], [])
        match, = self.run_agent("--match", old["key"], "--include-info")["findings"]
        self.assertEqual(match["id"], "INFO-0")
        self.assertEqual(match["evidence"]["return_check"], passed)
        for term in ("clock", "accept", "ready"):
            self.assertIn(term, match["review"].lower())

    def test_return_recovery_clips_both_traces_and_targets_source_ready(self):
        check = self.return_check()
        check["trace"][1:] *= 8
        ready = dict(check["trace"][-1], ready=True, expected="01", received="10",
                     inputs={"top.allow": 0, "top.gate": 1})
        path = check["trace"][1:-1] + [ready]
        check["recovery"] = {"trace": path, "changed_inputs": {"top.gate": 1}}
        self.write([dict(self.row, rule="Data_return", return_check=check)], [])
        item, = self.run_agent("--finding", self.row["id"])["findings"]
        result = item["evidence"]["return_check"]
        self.assertEqual(result["trace_omitted"], 5)
        self.assertEqual(result["recovery"], dict(check["recovery"], trace=path[:6] + path[-6:], trace_omitted=4))
        for term in ("loop_start", "return_check.trace", "recovery.trace", "top.gate=1", "source", "ready"):
            self.assertIn(term, item["review"])
        for term in ("payload mismatch", "continuous permission", "destination edge", "deadline"):
            self.assertNotIn(term, item["review"])

    def test_return_with_no_proof_or_without_a_direct_input_change(self):
        for status in ("unproven", "unsupported"):
            check = {"return_ready": "top.ready", "status": status, "trace": []}
            self.write([dict(self.row, rule="Data_return", return_check=check)], [])
            item, = self.run_agent("--finding", self.row["id"])["findings"]
            self.assertIn(status, item["review"])
            self.assertIn("take", item["review"])
        check = self.return_check()
        check["clock_model"] = "free"
        check["recovery"] = {"trace": [dict(check["trace"][-1], ready=True)]}
        self.write([dict(self.row, rule="Data_return", return_check=check)], [])
        item, = self.run_agent("--finding", self.row["id"])["findings"]
        self.assertIn("edge order", item["review"])

    def test_return_rejects_inconsistent_witnesses(self):
        check = self.return_check()
        take, dest, source = check["trace"]
        ready = dict(source, ready=True)
        for bad in (None, {}, dict(check, return_ready=" "), dict(check, status="proven"),
                    dict(check, classification="blocked"), dict(check, classification="unknown"),
                    dict(check, trace=[dest, dest, source]), dict(check, trace=[take, dest, ready]),
                    dict(check, trace=[take, ready, dest, source], loop_start=2),
                    dict(check, trace=[dict(source, take=True), dest, source]),
                    dict(check, recovery={"trace": [ready]}), dict(check, recovery={"trace": [dest, source]}),
                    dict(check, recovery={"trace": [dict(dest, ready=True)]}),
                    dict(check, recovery={"trace": [dest, ready], "changed_inputs": {"top.gate": 1}})):
            with self.subTest(bad=bad):
                self.write([dict(self.row, rule="Data_return", return_check=bad)], [])
                self.run_agent(error=True)
        row = dict(self.row, rule="Data_return", return_check=check)
        for bad in (dict(self.row, rule="Data_return"), dict(row, rule="Data_delivery"),
                    dict(row, delivery_check={}), dict(row, progress_check=self.starvation_check())):
            self.write([bad], [])
            self.run_agent(error=True)

    @staticmethod
    def source_check() -> dict:
        edge = dict(edge="S", ready=True, offer=True, accept=True, take=False, pending=False)
        return dict(return_ready="top.ready", source_offer="top.offer", accept="top.accept",
                    status="violated", failure="early_ready",
                    trace=[edge, dict(edge, offer=False, accept=False, pending=True)])

    def test_source_checks_use_distinct_keys_and_follow_both_bindings(self):
        check = dict(self.source_check(), status="proven", trace=[])
        check.pop("failure")
        keys = set()
        for rule, field in (("Data_ready", "ready_check"), ("Data_accept", "accept_check")):
            row = dict(self.row, rule=rule, category="INFO")
            self.write([dict(row, **{field: check})], [])
            first, = self.run_agent("--finding", row["id"], "--include-info")["findings"]
            keys.add(first["key"])
            self.assertIn("ready", first["review"].lower())
            changes = [{}, {"source_offer": "top.other"}, {"return_ready": "top.other"}, {"accept": "top.other"}]
            self.write([dict(row, id=f"INFO-{i}", **{field: dict(check, **change)})
                        for i, change in enumerate(changes)], [])
            match, = self.run_agent("--match", first["key"], "--include-info")["findings"]
            self.assertEqual(match["id"], "INFO-0")
        self.assertEqual(len(keys), 2)

    def test_source_ready_checks_pending_before_the_edge_and_clips(self):
        check = self.source_check()
        accepted, early = check["trace"]
        dest = dict(early, edge="D", ready=False)
        check["trace"] = [accepted, dict(dest, take=True), accepted] + [dest] * 16 + [early]
        self.write([dict(self.row, rule="Data_ready", ready_check=check)], [])
        item, = self.run_agent("--finding", self.row["id"])["findings"]
        evidence = item["evidence"]["ready_check"]
        self.assertEqual(evidence["trace_omitted"], 8)
        self.assertEqual(evidence["trace"][-1], early)
        for term in ("ready", "pending", "take"):
            self.assertIn(term, item["review"].lower())
        self.assertNotIn("overwrite", item["review"].lower())

    def test_source_accept_guidance_follows_the_actual_failure(self):
        check = self.source_check()
        edge = check["trace"][0]
        for failure, step, phrase in (
                ("missed_accept", dict(edge, accept=False), "missed"),
                ("accept_without_offer", dict(edge, offer=False), "without an offer"),
                ("accept_without_offer", dict(edge, offer=False, ready=False), "without an offer"),
                ("accept_without_ready", dict(edge, ready=False), "without ready")):
            self.write([dict(self.row, rule="Data_accept", accept_check=dict(check, failure=failure, trace=[step]))], [])
            item, = self.run_agent("--finding", self.row["id"])["findings"]
            self.assertIn(phrase, item["review"].lower())
            self.assertNotIn("payload", item["review"].lower())
        for status in ("unproven", "unsupported"):
            bound = dict(check, status=status, trace=[])
            bound.pop("failure")
            self.write([dict(self.row, rule="Data_accept", accept_check=bound)], [])
            item, = self.run_agent("--finding", self.row["id"])["findings"]
            self.assertIn(status, item["review"])

    def acceptance_modes(self) -> dict:
        check = self.source_check()
        edge = check["trace"][0]
        idle = dict(edge, offer=False, accept=False)
        missed = dict(edge, accept=False)
        extra = dict(edge, offer=False)
        busy = dict(edge, ready=False, pending=True)
        return dict(check, failure="missed_accept", trace=[idle] * 12 + [missed], failure_modes={
            "missed_accept": dict(status="violated", can_be_first=True, primary_trace=True),
            "accept_without_offer": dict(status="violated", can_be_first=True, trace=[idle] * 14 + [extra]),
            "accept_without_ready": dict(status="violated", can_be_first=False, trace=[idle] * 14 + [extra, busy]),
        })

    def test_acceptance_modes_preserve_key_and_clip_each_witness(self):
        check = self.acceptance_modes()
        modes = check.pop("failure_modes")
        self.write([dict(self.row, rule="Data_accept", accept_check=check)], [])
        old, = self.run_agent("--finding", self.row["id"])["findings"]
        check["failure_modes"] = modes
        self.write([dict(self.row, rule="Data_accept", accept_check=check)], [])
        item, = self.run_agent("--match", old["key"])["findings"]
        result = item["evidence"]["accept_check"]
        self.assertEqual(result["trace_omitted"], 1)
        self.assertEqual(result["trace"], old["evidence"]["accept_check"]["trace"])
        for name, original in modes.items():
            mode = result["failure_modes"][name]
            if name == check["failure"]:
                self.assertEqual(mode, original)
            else:
                self.assertEqual(mode["trace"], original["trace"][:6] + original["trace"][-6:])
                self.assertEqual(mode["trace_omitted"], len(original["trace"]) - 12)
        for term in ("missed", "accept_without_offer can occur first", "accept_without_ready requires an earlier"):
            self.assertIn(term, item["review"])

    def test_changes_follow_secondary_acceptance_errors_even_with_the_same_primary(self):
        check = self.acceptance_modes()
        row = dict(self.row, rule="Data_accept", accept_check=check)
        self.baseline([row])
        modes = check["failure_modes"]
        busy = modes["accept_without_ready"]
        self.write([row], [])
        key = self.run_agent("--finding", row["id"])["findings"][0]["key"]
        # A different witness of the same failure does not change the verdict.
        busy["trace"].insert(0, busy["trace"][0])
        self.write([row], [])
        self.assertEqual(self.compare()["total"], 0)
        independent = list(busy["trace"])
        independent[-2] = dict(independent[-2], offer=True)
        for mode, expected in [
                (dict(busy, trace=independent, can_be_first=True), "first"),
                ({"status": "proven"}, "unreachable"),
                ({"status": "unproven", "reason": "Depth limit"}, "unproven"),
                ({"status": "violated", "trace": busy["trace"], "reason": "Depth limit"}, "unknown_first")]:
            modes["accept_without_ready"] = mode
            self.write([row], [])
            change, = self.compare()["changes"]
            self.assertEqual((change["key"], change["change"]), (key, "changed"))
            for side, value in (("before", "dependent"), ("after", expected)):
                verdict = change[side]["accept_check"]
                self.assertEqual(verdict["failure"], "missed_accept")
                self.assertEqual(verdict["failure_modes"], {"missed_accept": "first",
                                                            "accept_without_offer": "first",
                                                            "accept_without_ready": value})
                self.assertNotIn("trace", verdict)

    def test_changes_distinguish_legacy_acceptance_from_proof(self):
        check = self.acceptance_modes()
        check.pop("failure_modes")
        row = dict(self.row, rule="Data_accept", accept_check=check)
        self.baseline([row])
        check.pop("failure")
        for status in ("proven", "unproven", "unsupported"):
            self.write([dict(row, accept_check=dict(check, status=status, trace=[]))], [])
            change, = self.compare()["changes"]
            old = change["before"]["accept_check"]["failure_modes"]
            self.assertEqual(old, {"missed_accept": "first", "accept_without_offer": "not_reported",
                                   "accept_without_ready": "not_reported"})
            expected = "unreachable" if status == "proven" else status
            self.assertEqual(change["after"]["accept_check"]["failure_modes"], dict.fromkeys(old, expected))

    def test_acceptance_modes_distinguish_inconclusive_searches(self):
        check = self.acceptance_modes()
        modes = check["failure_modes"]
        modes["accept_without_offer"] = dict(status="unproven", reason="Depth limit")
        limited = modes["accept_without_ready"]
        limited.pop("can_be_first")
        limited["reason"] = "Search limit"
        self.write([dict(self.row, rule="Data_accept", accept_check=check)], [])
        item, = self.run_agent("--finding", self.row["id"])["findings"]
        self.assertIn("accept_without_offer is unproven", item["review"])
        self.assertIn("whether accept_without_ready can occur first", item["review"])
        self.assertNotIn("requires an earlier", item["review"])
        modes["accept_without_offer"] = modes["accept_without_ready"] = {"status": "proven"}
        self.write([dict(self.row, rule="Data_accept", accept_check=check)], [])
        item, = self.run_agent("--finding", self.row["id"])["findings"]
        self.assertIn("missed", item["review"])

    def test_acceptance_modes_reject_contradictory_results(self):
        check = self.acceptance_modes()
        modes = check["failure_modes"]
        first, later = modes["accept_without_offer"], modes["accept_without_ready"]
        changed_pins = [dict(step, inputs={"top.extra": 0}) for step in first["trace"]]
        for bad in (None, [], {}, dict(modes, other={}), dict(modes, missed_accept={"status": "proven"}),
                    dict(modes, missed_accept=dict(modes["missed_accept"], primary_trace=1)),
                    dict(modes, missed_accept=dict(modes["missed_accept"], trace=check["trace"])),
                    dict(modes, accept_without_offer=dict(first, primary_trace=True)),
                    dict(modes, accept_without_offer=dict(first, trace=changed_pins)),
                    dict(modes, accept_without_offer={"status": "proven"}),
                    dict(modes, accept_without_ready=dict(later, can_be_first=0)),
                    dict(modes, accept_without_ready=dict(later, can_be_first=True)),
                    dict(modes, accept_without_ready=dict(later, trace=first["trace"])),
                    dict(modes, accept_without_ready=dict(later, trace=later["trace"][3:])),
                    dict(modes, accept_without_ready=dict(later, trace=[later["trace"][-1]])),
                    dict(modes, accept_without_ready=dict(later, status="proven")),
                    dict(modes, accept_without_ready={"status": "unproven", "reason": " "}),
                    dict(modes, accept_without_ready={"status": "violated", "trace": later["trace"]})):
            with self.subTest(bad=bad):
                self.write([dict(self.row, rule="Data_accept", accept_check=dict(check, failure_modes=bad))], [])
                self.run_agent(error=True)
        proven = dict(check, status="proven", trace=[])
        proven.pop("failure")
        for row in (dict(self.row, rule="Data_accept", accept_check=proven),
                    dict(self.row, rule="Data_delivery", delivery_check={"failure_modes": modes}),
                    dict(self.row, rule="Data_ready", ready_check=dict(self.source_check(), failure_modes=modes))):
            self.write([row], [])
            self.run_agent(error=True)

    def test_source_rejects_inconsistent_contracts_and_witnesses(self):
        check = self.source_check()
        accepted, early = check["trace"]
        dest = dict(early, edge="D", ready=False)
        for bad in (None, {}, dict(check, source_offer=" "), dict(check, return_ready=False),
                    dict(check, status="proven"), dict(check, status="violated", trace=[]),
                    dict(check, failure="missed_accept"), dict(check, trace=[early]),
                    dict(check, trace=[accepted, dict(early, pending=False)]),
                    dict(check, trace=[accepted, dict(dest, take=True), early]),
                    dict(check, trace=[accepted, dict(dest, offer=True), early]),
                    dict(check, trace=[accepted, dict(early, edge="D")]),
                    dict(check, trace=[accepted, dict(early, ready=1)]),
                    dict(check, trace=[accepted, early, early])):
            with self.subTest(bad=bad):
                self.write([dict(self.row, rule="Data_ready", ready_check=bad)], [])
                self.run_agent(error=True)
        row = dict(self.row, rule="Data_ready", ready_check=check)
        wrong = dict(check, failure="accept_without_ready", trace=[dict(accepted, offer=False, ready=False)])
        for bad in (dict(self.row, rule="Data_accept"), dict(row, rule="Data_return"),
                    dict(row, delivery_check={}), dict(row, accept_check={}), dict(row, return_check={}),
                    dict(self.row, rule="Data_accept", accept_check=wrong)):
            self.write([bad], [])
            self.run_agent(error=True)

    def test_source_checks_primary_inputs_only_on_their_sampled_edges(self):
        check = self.source_check()
        accepted, early = check["trace"]
        inputs = {"top.offer": 1, "top.rst_n": 1}
        source = dict(accepted, inputs=inputs)
        dest = dict(early, edge="D", ready=False, inputs=inputs)
        final = dict(early, inputs={**inputs, "top.offer": 0})
        check.update(reset="top.rst_n", reset_active=0, trace=[source, dest, final])
        self.write([dict(self.row, rule="Data_ready", ready_check=check)], [])
        self.run_agent()
        for pins in (inputs, {**inputs, "top.offer": 0, "top.rst_n": 0}, {"top.offer": 0}, []):
            check["trace"][-1] = dict(final, inputs=pins)
            self.write([dict(self.row, rule="Data_ready", ready_check=check)], [])
            self.run_agent(error=True)

    def test_mux_data_hold_recheck_follows_proof_rule_transition(self):
        early = dict(self.row, rule="Ac_cdc15", sync_type="mux_sync",
                     hold_check={"status": "violated"})
        self.write([early], [])
        key = self.run_agent("--finding", early["id"])["findings"][0]["key"]
        held = dict(early, id="INFO-3", category="INFO", rule="Ac_cdc01",
                    hold_check={"status": "proven"})
        other = dict(held, id="INFO-4")
        del other["hold_check"]
        self.write([held, other], [])
        result = self.run_agent("--match", key, "--include-info")
        self.assertEqual([(r["id"], r["rule"]) for r in result["findings"]], [("INFO-3", "Ac_cdc01")])
        self.write([dict(early, rule="Ac_cdc01", sync_type="none")], [])
        result = self.run_agent("--match", key)
        self.assertEqual(result["findings"][0]["evidence"]["hold_check"]["status"], "violated")

    def test_bad_selections_and_repeated_id(self):
        for args in [("--finding", "absent"), ("--finding", "WAIVED-1"), ("--offset", -1),
                     ("--group", "absent"), ("--match", "bogus"), ("--max-items", 0)]:
            with self.subTest(args=args):
                self.run_agent(*args, error=True)
        self.write([self.row, self.row], [])
        self.run_agent("--finding", "VIOLATION-7", error=True)
        self.assertEqual(run_main("--cdc", self.cdc, "--finding", "VIOLATION-7")[0], 2)
        self.cdc.write_text('{"crossings": [null]}')
        self.run_agent(error=True)


class ReportConvertTests(unittest.TestCase):
    def test_sarif_preserves_real_file_location_and_logical_cdc_path(self):
        conn = {"issues": [{"type": "WIDTH_MISMATCH", "severity": "ERROR",
                            "port": "top.u_a.o_data", "detail": "width differs",
                            "file": "tests/sv/width_mismatch.sv", "line": 7, "column": 4}]}
        cdc = {"crossings": [{"rule": "Ac_cdc01", "category": "VIOLATION",
                             "source": "top.q_a", "dest": "top.q_b",
                             "dest_file": "tests/cdc/basic/03_two_ff_sync.sv",
                             "dest_line": 8,
                             "recommendation": "insert synchronizer"}]}
        sarif = to_sarif(conn, cdc, Path.cwd())
        self.assertEqual(sarif["version"], "2.1.0")
        self.assertEqual(len(sarif["runs"]), 2)
        conn_result = sarif["runs"][0]["results"][0]
        self.assertEqual(conn_result["level"], "error")
        self.assertEqual(conn_result["locations"][0]["physicalLocation"]
                         ["artifactLocation"]["uri"], "tests/sv/width_mismatch.sv")
        cdc_result = sarif["runs"][1]["results"][0]
        self.assertEqual(cdc_result["ruleId"], "CDC/Ac_cdc01")
        self.assertEqual(cdc_result["locations"][0]["physicalLocation"]
                         ["region"]["startLine"], 8)

    def test_pr_summary_skips_waived_crossing(self):
        text = to_pr_comment(None, {"crossings": [
            {"category": "WAIVED", "rule": "Ac_cdc01", "dest": "top.q0"},
            {"category": "CAUTION", "rule": "Ac_cdc10", "dest": "top.q1"},
        ]})
        self.assertIn("1 finding.", text)
        self.assertIn("Ac_cdc10", text)
        self.assertNotIn("top.q0", text)

    def test_pr_summary_counts_read_right(self):
        # N6: "0 findings; showing the first 0." over an empty table, and
        # "1 findings".
        def crossings(number):
            return {"crossings": [{"category": "VIOLATION", "rule": "Ac_cdc01",
                                   "dest": f"top.q{index}"} for index in range(number)]}
        empty = to_pr_comment(None, crossings(0))
        self.assertIn("\nNo findings.\n", empty)
        self.assertNotIn("showing", empty)
        self.assertNotIn("| Mode |", empty)
        self.assertIn("\n1 finding.\n", to_pr_comment(None, crossings(1)))
        self.assertIn("\n2 findings.\n", to_pr_comment(None, crossings(2)))
        cut = to_pr_comment(None, crossings(3), max_items=2)
        self.assertIn("\n3 findings; showing the first 2.\n", cut)
        self.assertEqual(sum(line.startswith("| cdc") for line in cut.splitlines()), 2)

    def test_review_comment_candidates_require_source_location(self):
        conn = {"issues": [
            {"type": "WIDTH_MISMATCH", "severity": "WARN", "detail": "8 to 16",
             "file": "tests/sv/width_mismatch.sv", "line": 3},
            {"type": "CONVENTION", "detail": "no location"},
        ]}
        comments = to_pr_comments(conn, None, Path.cwd())
        self.assertEqual(len(comments), 1)
        self.assertEqual(comments[0]["path"], "tests/sv/width_mismatch.sv")
        self.assertEqual(comments[0]["line"], 3)
        self.assertEqual(comments[0]["side"], "RIGHT")


class SvlensCwdTests(unittest.TestCase):
    """svlens writes paths relative to its own cwd (rs-06)."""

    def setUp(self):
        self.repo = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.repo)
        (self.repo / "build").mkdir()
        self.conn = {"issues": [{"type": "WIDTH_MISMATCH", "severity": "ERROR",
                                 "port": "top.u.o", "detail": "w",
                                 "file": "../rtl/x.sv", "line": 5}]}
        self.cdc = {"crossings": [{"category": "VIOLATION", "rule": "Ac_cdc01",
                                   "source": "a", "dest": "b",
                                   "dest_file": "../rtl/x.sv", "dest_line": 9}]}

    def test_svlens_cwd_maps_parent_relative_paths_into_the_repo(self):
        paths = PathMapper(self.repo, self.repo / "build")
        comments = to_pr_comments(self.conn, self.cdc, paths)
        self.assertEqual([(c["path"], c["line"]) for c in comments],
                         [("rtl/x.sv", 5), ("rtl/x.sv", 9)])
        self.assertEqual(paths.outside, 0)

    def test_absolute_report_paths_are_made_repo_relative(self):
        conn = {"issues": [dict(self.conn["issues"][0],
                                file=str(self.repo / "rtl" / "x.sv"))]}
        sarif = to_sarif(conn, None, PathMapper(self.repo, Path("/elsewhere")))
        self.assertEqual(sarif["runs"][0]["results"][0]["locations"][0]
                         ["physicalLocation"]["artifactLocation"]["uri"], "rtl/x.sv")

    def test_symlinked_directory_inside_the_repo_keeps_its_repo_path(self):
        shared = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, shared)
        (self.repo / "ip").symlink_to(shared, target_is_directory=True)
        paths = PathMapper(self.repo)
        self.assertEqual(paths.relative("ip/fifo.sv"), "ip/fifo.sv")
        self.assertEqual(paths.relative(str(shared / "fifo.sv")), None)
        self.assertEqual(paths.outside, 1)

    def test_paths_outside_the_repo_are_counted_and_warned_about(self):
        report = self.repo / "build" / "connect_report.json"
        report.write_text(json.dumps(self.conn))
        status, stdout, stderr = run_main("--conn", report, "--repo-root", self.repo,
                                          "--format", "pr-comments-json")
        self.assertEqual(status, 0)
        self.assertEqual(json.loads(stdout), [])
        self.assertIn("1 finding location(s) are outside --repo-root", stderr)
        self.assertIn("--svlens-cwd", stderr)

        status, stdout, stderr = run_main("--conn", report, "--repo-root", self.repo,
                                          "--svlens-cwd", self.repo / "build",
                                          "--format", "pr-comments-json")
        self.assertEqual(json.loads(stdout)[0]["path"], "rtl/x.sv")
        self.assertEqual(stderr, "")

    def test_relative_svlens_cwd_is_relative_to_the_current_directory(self):
        report = self.repo / "build" / "connect_report.json"
        report.write_text(json.dumps(self.conn))
        elsewhere = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, elsewhere)
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(elsewhere)
        status, stdout, stderr = run_main("--conn", report, "--repo-root", self.repo,
                                          "--svlens-cwd", "build",
                                          "--format", "pr-comments-json")
        self.assertEqual((status, json.loads(stdout)), (0, []))
        self.assertIn(f"resolved against --svlens-cwd {Path.cwd() / 'build'}", stderr)
        self.assertIn("relative to the current directory, not to --repo-root", stderr)

        os.chdir(self.repo)
        status, stdout, stderr = run_main("--conn", report, "--svlens-cwd", "build",
                                          "--format", "pr-comments-json")
        self.assertEqual(json.loads(stdout)[0]["path"], "rtl/x.sv")
        self.assertEqual(stderr, "")


class InfoCrossingTests(unittest.TestCase):
    """Recognized synchronizers are not alerts (rs-08)."""

    def test_data_hold_preserves_rule_guidance_without_legacy_downgrade_advice(self):
        structural = ("[Ac_cdc08] Check top.sink capture. "
                      "[Ac_cdc11] Check independent receivers.")
        legacy = (" No structural evidence clears this crossing. If, and only if, this is intentional "
                  "protocol assumption that structure cannot prove, declare it as protocol-assumed "
                  "in a --declare file (with the reason) to downgrade it on that designer declaration.")
        for status in ("violated", "conditional", "proven", "unproven"):
            row = dict(SYNCHRONIZED, category="VIOLATION", hold_check={"status": status},
                       recommendation=structural + legacy)
            if status in ("violated", "conditional"):
                row.update(category="INFO", declaration={"id": "D"})
            cdc = {"crossings": [row]}
            alert, = to_sarif(None, cdc, Path.cwd())["runs"][0]["results"]
            comment, = to_pr_comments(None, cdc, Path.cwd())
            for text in (alert["message"]["text"], comment["body"], to_pr_comment(None, cdc)):
                self.assertIn("Data-hold is " + status, text)
                self.assertIn(structural, text)
                self.assertNotIn("--declare", text)
                self.assertNotIn("no action required", text)

    def test_info_crossings_are_left_out_by_default(self):
        cdc = {"crossings": [SYNCHRONIZED]}
        self.assertEqual(to_sarif(None, cdc, Path.cwd())["runs"][0]["results"], [])
        self.assertEqual(to_pr_comments(None, cdc, Path.cwd()), [])
        text = to_pr_comment(None, cdc)
        self.assertIn("No findings.", text)
        self.assertIn("1 informational CDC crossing (INFO), such as recognized synchronizers, "
                      "is not listed; pass --include-info to list it.", text)
        self.assertNotIn("| Mode |", text)

    def test_included_info_crossings_never_say_synchronization_is_required(self):
        cdc = {"crossings": [SYNCHRONIZED]}
        result = to_sarif(None, cdc, Path.cwd(), include_info=True)["runs"][0]["results"][0]
        self.assertEqual(result["level"], "note")
        self.assertNotIn("synchronization is required", result["message"]["text"])
        self.assertIn("two_ff synchronizer", result["message"]["text"])
        comment = to_pr_comments(None, cdc, Path.cwd(), include_info=True)[0]
        self.assertTrue(comment["body"].endswith("no action required"))
        text = to_pr_comment(None, cdc, include_info=True)
        row = [line for line in text.splitlines() if line.startswith("| cdc")][0]
        self.assertTrue(row.rstrip(" |").endswith("no action required"), row)

    def test_info_crossing_with_recommendation_keeps_it(self):
        gated = dict(SYNCHRONIZED, sync_type="none",
                     recommendation="[Ac_cdc01] Gated-clock crossing — verify clock gating is safe")
        result = to_sarif(None, {"crossings": [gated]}, Path.cwd(),
                          include_info=True)["runs"][0]["results"][0]
        self.assertIn("Gated-clock crossing", result["message"]["text"])


class GarbledConnIssueTests(unittest.TestCase):
    """Text-scan conn rules report file text as 'port' and no file (rs-07)."""

    ISSUES = {"issues": [
        {"type": "CONVENTION", "severity": "INFO",
         "port": "rtl/x.sv.rtl/x.sv:13", "detail": "line length 131 exceeds max 100",
         "line": 13, "column": 101},
        {"type": "CONVENTION", "severity": "INFO", "port": "rtl/x.sv.2",
         "detail": "bare integer literal", "line": 454},
        {"type": "SYNTH_RISK", "severity": "WARN", "port": "top.u_a[0].y_latch",
         "detail": "latch", "line": 16},
        {"type": "DANGLING_OUTPUT", "severity": "WARN", "detail": "unused"},
    ]}

    def test_sarif_uses_only_hierarchical_names_as_logical_locations(self):
        results = to_sarif(self.ISSUES, None, Path.cwd())["runs"][0]["results"]
        self.assertEqual(len(results), 4)
        self.assertEqual(results[0]["locations"], [])
        self.assertEqual(results[1]["locations"], [])
        self.assertIn("(line 13; svlens reported no source file)",
                      results[0]["message"]["text"])
        self.assertEqual(results[2]["locations"][0]["logicalLocations"],
                         [{"fullyQualifiedName": "top.u_a[0].y_latch"}])
        self.assertEqual(results[3]["locations"], [])

    def test_pr_summary_shows_line_without_garbled_port(self):
        text = to_pr_comment(self.ISSUES, None)
        self.assertNotIn("rtl/x.sv.rtl", text)
        self.assertIn("| line 13 |", text)
        self.assertIn("| line 16 (top.u_a[0].y_latch) |", text)
        self.assertIn("| <no location> |", text)
        self.assertEqual(to_pr_comments(self.ISSUES, None, Path.cwd()), [])


class CliErrorTests(unittest.TestCase):
    """Bad inputs give a one-line error, not a traceback (rs-17)."""

    def setUp(self):
        self.work = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.work)
        self.conn = self.work / "connect_report.json"
        self.conn.write_text(json.dumps({"issues": [], "connections": []}))
        self.cdc = self.work / "cdc_report.json"
        self.cdc.write_text(json.dumps({"crossings": []}))

    def test_missing_input_is_a_clear_error(self):
        status, _, stderr = run_main("--conn", self.work / "missing.json")
        self.assertEqual(status, 2)
        self.assertIn("cannot read --conn", stderr)
        self.assertIn("No such file or directory", stderr)
        self.assertNotIn("Traceback", stderr)

    def test_directory_input_is_a_clear_error(self):
        status, _, stderr = run_main("--cdc", self.work)
        self.assertEqual(status, 2)
        self.assertIn("is a directory", stderr)
        self.assertIn("cdc_report.json", stderr)

    def test_non_utf8_input_is_a_clear_error(self):
        binary = self.work / "binary.json"
        binary.write_bytes(b"\xff\xfe")
        status, _, stderr = run_main("--conn", binary)
        self.assertEqual(status, 2)
        self.assertIn("is not a UTF-8 JSON report", stderr)
        self.assertIn("connect_report.json", stderr)
        self.assertNotIn("Traceback", stderr)
        self.assertEqual(len([line for line in stderr.splitlines()
                              if "error:" in line]), 1)

    def test_invalid_json_is_a_clear_error(self):
        bad = self.work / "bad.json"
        bad.write_text("{")
        status, _, stderr = run_main("--conn", bad)
        self.assertEqual(status, 2)
        self.assertIn("is not valid JSON", stderr)

    def test_swapped_reports_are_detected(self):
        status, _, stderr = run_main("--conn", self.cdc, "--cdc", self.conn)
        self.assertEqual(status, 2)
        self.assertIn("were --conn and --cdc swapped?", stderr)
        status, _, stderr = run_main("--cdc", self.conn)
        self.assertEqual(status, 2)
        self.assertIn("pass it with --conn", stderr)

    def test_output_parent_directory_is_created(self):
        target = self.work / "new" / "dir" / "svlens.sarif"
        status, _, stderr = run_main("--conn", self.conn, "--output", target)
        self.assertEqual((status, stderr), (0, ""))
        self.assertEqual(json.loads(target.read_text())["version"], "2.1.0")

    def test_unwritable_output_is_a_clear_error(self):
        status, _, stderr = run_main("--conn", self.conn, "--output", self.conn / "x.sarif")
        self.assertEqual(status, 2)
        self.assertIn("cannot write --output", stderr)


class PythonVersionTests(unittest.TestCase):
    """report_convert.py needs Python 3.10+ and says so (rs-18)."""

    def test_old_python_gets_a_clear_message(self):
        self.assertIn("requires Python 3.10 or newer (found 3.9.18)",
                      python_version_error((3, 9, 18, "final", 0)) or "")
        self.assertIsNone(python_version_error((3, 10, 0)))

    SOURCE_PATH = SCRIPTS / "report_convert.py"

    def test_script_compiles_on_python_3_6(self):
        # The version check can only run if older interpreters can compile
        # the script: no 3.7+ syntax, and no "from __future__ import
        # annotations", which is a compile error before Python 3.7.
        tree = ast.parse(self.SOURCE_PATH.read_text(), feature_version=(3, 6))
        futures = [alias.name for node in ast.walk(tree)
                   if isinstance(node, ast.ImportFrom) and node.module == "__future__"
                   for alias in node.names]
        self.assertEqual(futures, [])

    def test_version_check_runs_before_any_3_10_only_code(self):
        source = self.SOURCE_PATH.read_text()
        tree = ast.parse(source)
        gate = next(index for index, node in enumerate(tree.body)
                    if isinstance(node, ast.If) and "__main__" in ast.unparse(node.test))
        # Annotations are evaluated at definition time; none may run before
        # the check (PEP 604 unions and builtin generics fail on 3.6-3.9).
        for node in tree.body[:gate]:
            for inner in ast.walk(node):
                self.assertNotIsInstance(inner, ast.AnnAssign)
                if isinstance(inner, ast.arg):
                    self.assertIsNone(inner.annotation, inner.arg)
                if isinstance(inner, ast.FunctionDef):
                    self.assertIsNone(inner.returns, inner.name)
        namespace = {"__name__": "__main__"}
        with mock.patch.object(sys, "version_info", (3, 6, 15, "final", 0)):
            with self.assertRaises(SystemExit) as caught:
                exec(compile(source, str(self.SOURCE_PATH), "exec"), namespace)
        self.assertEqual(caught.exception.code,
                         "report_convert.py requires Python 3.10 or newer (found 3.6.15)")
        self.assertNotIn("PathMapper", namespace)
        self.assertNotIn("argparse", namespace)

    def test_help_states_the_python_requirement(self):
        status, stdout, _ = run_main("--help")
        self.assertEqual(status, 0)
        self.assertIn("Requires Python 3.10 or newer", stdout)
        self.assertIn("--svlens-cwd", stdout)
        self.assertIn("--include-info", stdout)
        self.assertIn("relative to the current directory", stdout)


if __name__ == "__main__":
    unittest.main()
