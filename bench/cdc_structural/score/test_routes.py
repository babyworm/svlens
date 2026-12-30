"""Mutate graph and alert evidence independently of svlens."""

import copy
import json
import tempfile
import unittest
from collections import Counter
from pathlib import Path
from unittest.mock import patch

if __package__:
    from . import score
else:
    import score

routes = score.route_pairs


def network(flags=0, kind="aligned", other=None):
    item = {"primary": {"kind": kind, "source": [0, 1], "dest": [0, 1]}}
    if other:
        item["alternate"] = dict(item["primary"], kind=other)
    return {
        "nodes": [{"name": "top.s"}, {"name": "top.q"}],
        "edges": [[0, 1, flags, 1]],
        "steps": [{"name": "top.q"}],
        "bit_maps": [item],
        "edge_bits": [0],
    }


def crossing():
    return {
        "source": "top.s",
        "dest": "top.q",
        "category": "VIOLATION",
        "rule": "Ac_cdc01",
        "severity": "high",
        "sync_type": "none",
    }


def evaluate(net, rows, expected="data"):
    alerts = [("s", "q", "absent" if expected == "absent" else "raw")]
    case = routes.Case("demo", "one", "", alerts, [("s", "q", expected)])
    result = score.route_empty()
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp, "report.html")
        report.write_text(
            '<script id="network-data" type="application/json">' + json.dumps(net) + "</script>"
        )
        score.add_route(result, case, rows, routes.Network(report))
    return result["alerts"], result["graph"]


class RouteScores(unittest.TestCase):
    def test_graph_only_export_reads_the_requested_file(self):
        def analyze(cmd, cwd, **kwargs):
            self.assertEqual(cmd[cmd.index("--format") + 1], "json")
            self.assertEqual(cmd.count("--network-json"), 1)
            Path(cwd, "cdc_report.json").write_text(json.dumps({
                "summary": {"violations": 1, "cautions": 0}, "crossings": [crossing()],
            }))
            Path(cwd, "cdc_network.json").write_text(json.dumps(network()))
            return score.subprocess.CompletedProcess(cmd, 1)

        with patch.object(score.subprocess, "run", side_effect=analyze):
            rows, net = score.analyze("svlens", "", ["--network-json"], graph=True)
        self.assertEqual(rows, [crossing()])
        self.assertEqual(net.names, ["top.s", "top.q"])

    def test_fixed_populations(self):
        counts = Counter()
        kinds = Counter()
        cases = set()
        for case in routes.cases():
            key = case.family, case.name
            self.assertNotIn(key, cases)
            cases.add(key)
            counts[case.family] += len(case.alerts)
            kinds.update(role for _, _, role in case.graph)
        self.assertEqual(kinds, {"data": 1838, "control": 828, "both": 39, "absent": 2676})
        self.assertEqual(
            counts,
            {
                "routes/enable": 30,
                "routes/mux": 48,
                "routes/pages": 64,
                "routes/pages/writes": 36,
                "routes/cone": 32,
                "routes/roles": 16,
                "tasks/rewrite/raw": 16,
                "tasks/rewrite/sync": 16,
                "tasks/rewrite/in_budget": 8,
                "tasks/rewrite/over_budget": 8,
                "tasks/bindings/aliases": 10,
                "tasks/bindings/repeated": 6,
                "tasks/bindings/calls": 8,
                "tasks/bindings/lanes": 24,
                "tasks/bindings/slices": 32,
                "tasks/bindings/selectors": 10,
                "tasks/bindings/case_keys": 12,
                "tasks/bindings/formals": 36,
                "tasks/bindings/packing": 32,
                "tasks/bindings/casts": 32,
                "tasks/bindings/locals": 22,
                "tasks/bindings/guards": 16,
                "tasks/bindings/functions": 28,
                "tasks/bindings/function_branches": 16,
                "tasks/bindings/control_flow": 192,
                "tasks/bindings/branch_effects": 120,
                "tasks/bindings/branch_effects_lanes": 288,
                "tasks/bindings/branch_effects_split": 168,
                "tasks/bindings/branch_effects_gaps": 54,
                "tasks/bindings/branch_effects_overlap": 342,
                "tasks/bindings/branch_effects_indexed": 358,
                "tasks/bindings/branch_effects_bounds": 142,
                "tasks/bindings/branch_effects_shared": 204,
                "tasks/bindings/branch_effects_overlay": 576,
                "tasks/bindings/branch_effects_address_overlay": 384,
                "tasks/bindings/branch_effects_local_index": 336,
                "tasks/bindings/branch_effects_constant_index": 240,
                "tasks/bindings/branch_effects_shared_updates": 360,
                "tasks/bindings/branch_effects_correlated": 228,
                "tasks/bindings/branch_effects_words": 96,
                "tasks/bindings/branch_effects_copyout": 54,
                "tasks/bindings/branch_effects_mixed": 84,
                "tasks/bindings/loop": 6,
                "tasks/bindings/counted": 30,
                "tasks/bindings/counter_index": 12,
                "tasks/bindings/two_state": 36,
                "tasks/bindings/complementary_branches": 10,
                "tasks/bindings/actual_slots": 30,
                "tasks/bindings/actual_nested": 20,
                "tasks/bindings/actual_guards": 16,
                "tasks/bindings/actual_width": 16,
                "tasks/bindings/effect_capture": 16,
                "tasks/bindings/effect_writes": 16,
                "tasks/bindings/effect_calls": 16,
                "tasks/bindings/effect_order": 16,
                "tasks/bindings/predecessor": 32,
                "tasks/bindings/predecessor_single": 6,
                "tasks/bindings/references": 48,
                "tasks/bindings/reference_updates": 24,
                "tasks/bounded/folded": 56,
                "tasks/bounded/pressure": 10,
                "tasks/priority/writes": 44,
                "tasks/priority/pressure": 8,
            },
        )

    def test_identical_evidence_is_rescored_against_all_four_task_references(self):
        report = score.stage_empty()
        with tempfile.TemporaryDirectory() as tmp:
            html = Path(tmp, "report.html")
            html.write_text('<script id="network-data" type="application/json">{"nodes":[],"edges":[]}</script>')
            graph = routes.Network(html)
            for case in routes.cases():
                score.add_stages(report, case, [], graph)
        self.assertEqual(report["designs"], 113)
        self.assertEqual(len(report["differences"]), 13)
        for stage, positive in (("settled", 233), ("noopt", 242), ("proc", 239), ("opt", 233)):
            for view in ("alerts", "graph"):
                result = report["views"][stage][view]
                self.assertEqual((result["labels"], result["fn"], result["tn"]), (384, positive, 384 - positive))
        roles = report["differences"]["repeated_not:top.t->top.q"]["roles"]
        self.assertEqual(roles, {"settled": "absent", "noopt": "control", "proc": "control", "opt": "absent"})

    def test_a_missing_pin_label_cannot_change_the_denominator_between_stages(self):
        case = next(c for c in routes.cases() if c.name == "repeated_not")
        assert case.stages
        del case.stages["opt"]["q"]["t"]
        with self.assertRaisesRegex(ValueError, "opt.*pair"):
            list(routes.stage_cases(case))

    def test_a_same_clock_function_write_changes_the_graph_without_a_cdc_alert(self):
        case = next(c for c in routes.cases() if c.family == "tasks/bindings/branch_effects"
                    and c.name == "direct_after_dst")
        self.assertIn(("p", "snapshot", "data"), case.graph)
        self.assertIn(("t", "snapshot", "control"), case.graph)
        self.assertIn(("u", "snapshot", "absent"), case.graph)
        self.assertEqual([(s, d) for s, d, role in case.alerts if role == "raw"], [("u", "q")])

    def test_repeated_selector_pin_paths_survive_settled_independence(self):
        for name in ("repeat_true", "repeat_false", "repeat_control"):
            case = next(c for c in routes.cases() if c.family == "tasks/bindings/guards" and c.name == name)
            self.assertIn(("t", "q", "both"), case.graph)
            self.assertIn(("t", "q", "raw"), case.alerts)

    def test_empty_report_does_not_earn_live_pairs(self):
        alerts, graph = evaluate({"nodes": [], "edges": []}, [])
        self.assertEqual((alerts["fn"], graph["fn"]), (1, 1))
        self.assertEqual(len(graph["unbound"]), 1)
        self.assertEqual(graph["verified"], 0)
        alerts, graph = evaluate({"nodes": [], "edges": []}, [], "absent")
        self.assertEqual((alerts["tn"], graph["tn"]), (1, 1))
        self.assertEqual(graph["verified"], 0)

    def test_duplicate_evidence_scores_one_pair(self):
        net = network()
        net["edges"] *= 2
        net["edge_bits"] *= 2
        alerts, graph = evaluate(net, [crossing(), crossing()])
        for view in (alerts, graph):
            self.assertEqual((view["labels"], view["tp"], len(view["duplicates"])), (1, 1, 1))
        self.assertEqual(graph["verified"], 0)

    def test_wrong_role_in_flag_or_map_and_wrong_severity(self):
        for net in (network(16), network(0, "control"), network(16, "control"), network(32)):
            alerts, graph = evaluate(net, [dict(crossing(), severity="medium")])
            self.assertEqual((alerts["tp"], graph["tp"]), (1, 1))
            self.assertEqual(len(alerts["wrong_severity"]), 1)
            self.assertEqual(len(graph["wrong_role"]), 1)
            self.assertEqual(graph["verified"], 0)

    def test_both_roles_need_both_witnesses(self):
        for flags, first, other in ((32, "aligned", "control"), (96, "control", "aligned")):
            _, graph = evaluate(network(flags, first, other), [crossing()], "both")
            self.assertEqual(graph["verified"], 1)
            self.assertEqual(bool(graph["partial"]), bool(flags & 64))
        _, graph = evaluate(network(32, "control"), [crossing()], "both")
        self.assertEqual(len(graph["wrong_role"]), 1)
        self.assertEqual(graph["verified"], 0)

    def test_wrong_lane_cannot_confirm_a_role(self):
        net = network()
        net["bit_maps"][0]["primary"]["dest"] = [1, 2]
        _, graph = evaluate(net, [crossing()])
        self.assertEqual(len(graph["wrong_bits"]), 1)
        self.assertEqual(graph["verified"], 0)
        with self.assertRaises(ValueError):
            evaluate(network(0, "unknown"), [crossing()])

    def test_every_exported_lane_is_checked_including_ones_without_an_rtl_example(self):
        item = network()
        record = item["bit_maps"][0]
        record["count"] = 2
        _, graph = evaluate(item, [crossing()])
        self.assertEqual((graph["verified"], len(graph["unverified"])), (0, 1))
        record["more"] = [dict(record["primary"], dest=[1, 2])]
        _, graph = evaluate(item, [crossing()])
        self.assertEqual((graph["verified"], len(graph["wrong_bits"])), (0, 1))
        record["more"][0]["kind"] = "control"
        _, graph = evaluate(item, [crossing()])
        self.assertEqual((graph["verified"], len(graph["wrong_role"])), (0, 1))

    def test_no_bit_info_is_only_a_graph_false_pair(self):
        info = dict(
            crossing(), category="INFO", severity="info", hold_check={"reason": "No bit of s reaches q."}
        )
        alerts, graph = evaluate(network(), [info], "absent")
        self.assertEqual((alerts["tn"], graph["fp"]), (1, 1))
        self.assertEqual((len(graph["graph_only"]), len(graph["no_bit_info"])), (1, 1))
        alerts, graph = evaluate(network(), [info, crossing()], "absent")
        self.assertEqual((alerts["fp"], graph["fp"]), (1, 1))
        self.assertFalse(graph["graph_only"])

    def test_structured_path_exclusions_do_not_depend_on_english_wording(self):
        for kind in ("control_simplified", "no_bit_path", "guard_blocked"):
            info = dict(crossing(), category="INFO", severity="info",
                        hold_check={"status": "proven", "path_exclusion": kind})
            alerts, graph = evaluate(network(), [info], "absent")
            self.assertEqual((alerts["tn"], graph["fp"], len(graph["no_bit_info"])), (1, 1, 1))

    def test_edge_without_a_route_or_mapping_cannot_verify_role(self):
        net = network()
        missing = copy.deepcopy(net)
        missing["edges"][0].pop()
        net["edge_bits"] = [None]
        for item in (net, missing):
            _, graph = evaluate(item, [crossing()])
            self.assertEqual((graph["tp"], graph["verified"], len(graph["unverified"])), (1, 0, 1))

    def test_invalid_node_references_and_duplicate_names_fail(self):
        net = network()
        net["edges"][0][0] = -1
        with self.assertRaises(ValueError):
            evaluate(net, [crossing()])
        net = network()
        net["nodes"].append(net["nodes"][0])
        with self.assertRaises(ValueError):
            evaluate(net, [crossing()])

    def test_recoverable_calls_and_true_limits_keep_distinct_coverage(self):
        results = {}
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp, "report.html")
            report.write_text(
                '<script id="network-data" type="application/json">{"nodes":[],"edges":[]}</script>'
            )
            net = routes.Network(report)
            for case in routes.cases():
                if not case.notice:
                    continue
                result = results.setdefault(case.family, score.route_empty())
                score.add_route(result, case, [], net)
        totals = {k: (len(r["coverage"]), sum(x["match"] for x in r["coverage"].values()))
                  for k, r in results.items()}
        self.assertEqual(totals, {"tasks/rewrite/in_budget": (4, 4), "tasks/rewrite/over_budget": (4, 4),
                                  "tasks/bounded/folded": (27, 27), "tasks/bounded/pressure": (5, 0),
                                  "tasks/priority/writes": (20, 20), "tasks/priority/pressure": (4, 0)})
        folded = results["tasks/bounded/folded"]
        self.assertEqual((folded["alerts"]["fn"], folded["graph"]["fn"]), (30, 39))
        self.assertEqual(len(folded["alerts"]["missing_info"]), 2)
        pressure = results["tasks/bounded/pressure"]
        self.assertEqual((pressure["alerts"]["fn"], pressure["graph"]["fn"]), (9, 9))

    def test_task_limit_diagnostic_does_not_clear_missing_alerts(self):
        sample = next(c for c in routes.cases() if c.family == "tasks/bounded/pressure")
        assert sample.notice is not None
        task, kind, limit = sample.notice
        row = {
            "source": "top." + task,
            "category": "INFO",
            "rule": "Setup_task",
            "task_limit": {"kind": kind, "limit": limit},
        }
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp, "report.html")
            report.write_text(
                '<script id="network-data" type="application/json">{"nodes":[],"edges":[]}</script>'
            )
            for seen, wanted in (([row], True), ([], False), ([row, row], False)):
                result = score.route_empty()
                score.add_route(result, sample, seen, routes.Network(report))
                self.assertEqual(result["coverage"][sample.name]["match"], wanted)
                self.assertTrue(result["alerts"]["fn"])
                deep = score.route_empty()
                score.add_route(deep, sample, seen, routes.Network(report), deep_tasks=True)
                self.assertEqual(deep["coverage"][sample.name]["match"], not seen)
                self.assertEqual(deep["alerts"], result["alerts"])
                self.assertEqual(deep["graph"], result["graph"])
