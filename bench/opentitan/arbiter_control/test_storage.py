"""Exercise interval parsing and the mask-to-storage score with synthetic reports."""

import json
import unittest
from unittest.mock import patch

if __package__:
    from . import compare_storage
else:
    import compare_storage

score = compare_storage.score


def fixture():
    graph: dict = {"nodes": [], "edges": [], "edge_bits": [], "bit_maps": [], "path_limited": False}
    rows = []
    for number in (24, *range(31, 43)):
        stem = f"branch.u_sm1_{number}."
        source = stem + "gen_arb_ppc.u_reqarb.gen_normal_case.mask"
        dest = stem + "u_devicefifo.reqfifo.gen_normal_fifo.gen_depth_gt1.storage"
        i = len(graph["nodes"])
        graph["nodes"].extend([
            {"name": source, "width": 2, "reset_async": True, "reset_polarity": "active_low"},
            {"name": dest, "width": 212},
        ])
        graph["edges"].append([i, i + 1, 30])
        graph["edge_bits"].append(len(rows))
        primary = {"source": [0, 2], "dest": [1, 106], "kind": "control"}
        graph["bit_maps"].append({"count": 2, "primary": primary})
        rows.append({"source": source, "dest": dest, "rule": "Rdc_crossing", "source_domain": "clk_main_i",
                         "dest_domain": "clk_main_i", "rationale": (
                             "Same-clock [1:0] -> [105:1] control [1:0] -> [211:107] control"
                             " path with asynchronous resets branch.rst_main_ni (active low) -> none.")})
    return {"crossings": rows}, graph


class StorageScore(unittest.TestCase):
    def test_json_network_with_and_without_the_rdc_check(self):
        def run(cmd, cwd, **kwargs):
            self.assertIn("--network-json", cmd)
            self.assertEqual(cmd[cmd.index("--format") + 1], "json")
            report, graph = fixture()
            for item in graph["bit_maps"]:
                item.update(count=2, alternate=dict(item["primary"], dest=[107, 212]))
            (cwd / "cdc_network.json").write_text(json.dumps(graph))
            if "--extended-checks" in cmd:
                (cwd / "cdc_report.json").write_text(json.dumps(report))

        with (patch.object(compare_storage, "stage_cut", return_value=["top.sv"]),
              patch.object(compare_storage, "executable", return_value="svlens"),
              patch.object(compare_storage.subprocess, "run", side_effect=run)):
            for graph_only in (False, True):
                with self.subTest(graph_only=graph_only):
                    result = compare_storage.compare(".", network_json=True, graph_only=graph_only)
                    self.assertEqual((result["tp"], result["tn"]), (5460, 52))

    def test_exact(self):
        result = score(*fixture())
        self.assertEqual((result["tp"], result["tn"], result["fp"], result["fn"]), (5460, 52, 0, 0))

    def test_graph_only_uses_hidden_intervals_without_an_rdc_report(self):
        _, graph = fixture()
        with self.assertRaisesRegex(ValueError, "Incomplete"):
            score(None, graph)
        for item in graph["bit_maps"]:
            item.update(count=3, alternate=dict(item["primary"], dest=[107, 210]),
                        more=[dict(item["primary"], dest=[210, 212])])
        result = score(None, graph)
        self.assertEqual((result["tp"], result["tn"], result["fp"], result["fn"]), (5460, 52, 0, 0))
        last = graph["bit_maps"][0]["more"][0]
        last["aligned"] = True
        self.assertEqual(score(None, graph)["missing"], [(24, 0, 211), (24, 1, 210)])
        for field, value in (("kind", "data"), ("dest", [210, 213]), ("source", [0, 1]),
                             ("aligned", 1), ("source", [0, 2.0])):
            with self.subTest(field=field, value=value):
                original = last[field]
                last[field] = value
                with self.assertRaises(ValueError):
                    score(None, graph)
                last[field] = original

    def test_extra_graph_intervals_must_also_agree_with_the_rdc(self):
        report, graph = fixture()
        graph["bit_maps"][0]["more"] = [{"source": [0, 2], "dest": [107, 211], "kind": "control"}]
        with self.assertRaisesRegex(ValueError, "disagrees"):
            score(report, graph)

    def test_overlapping_full_width_routes_count_each_pin_once(self):
        report, graph = fixture()
        for row, mapping in zip(report["crossings"], graph["bit_maps"], strict=True):
            row["rationale"] = ("Same-clock [0] -> [211:0] control [1:0] -> [211:0] control [1] -> [211:0] control"
                                " path with asynchronous resets branch.rst_main_ni (active low) -> none.")
            mapping.update(count=3, primary={"source": [0, 1], "dest": [0, 212], "kind": "control"})
        result = score(report, graph)
        self.assertEqual((result["tp"], result["fp"]), (5460, 52))
        self.assertEqual(result["extra"][:4], [(24, 0, 0), (24, 0, 106), (24, 1, 0), (24, 1, 106)])

    def test_unshown_gap_in_second_row_is_still_a_miss(self):
        report, graph = fixture()
        row = report["crossings"][0]
        row["rationale"] = row["rationale"].replace("[211:107]", "[210:107]")
        self.assertEqual(score(report, graph)["missing"], [(24, 0, 211), (24, 1, 211)])

    def test_same_width_range_requires_independent_pin_coverage(self):
        report, graph = fixture()
        row = report["crossings"][0]
        row["rationale"] = row["rationale"].replace(
            "[1:0] -> [211:107] control",
            "[1:0] -> [209:107] control [0] -> [211:210] control [1:0] -> [211:210] control [1] -> [211:210] control")
        graph["bit_maps"][0]["count"] = 5
        self.assertEqual(score(report, graph)["tp"], 5460)
        row["rationale"] = row["rationale"].replace("[1] -> [211:210]", "[1] -> [211]")
        with self.assertRaisesRegex(ValueError, "aligned"):
            score(report, graph)

    def test_reject_incomplete_or_inconsistent_evidence(self):
        for change in ("count", "missing", "duplicate", "mixed", "partial", "limit", "example", "bounds", "reset",
                       "ambiguous"):
            with self.subTest(change=change):
                report, graph = fixture()
                rows = report["crossings"]
                if change == "count":
                    graph["bit_maps"][0]["count"] += 1
                elif change == "missing":
                    rows.pop()
                elif change == "duplicate":
                    rows.append(rows[0])
                elif change == "mixed":
                    rows[0]["rationale"] = rows[0]["rationale"].replace("control", "data", 1)
                elif change == "partial":
                    graph["edges"][0][2] |= 64
                elif change == "limit":
                    graph["path_limited"] = True
                elif change == "example":
                    graph["bit_maps"][0]["primary"]["dest"] = [0, 212]
                elif change == "bounds":
                    rows[0]["rationale"] = rows[0]["rationale"].replace("[211:107]", "[212:107]")
                elif change == "reset":
                    graph["nodes"][1]["reset"] = "other_reset"
                elif change == "ambiguous":
                    rows[0]["rationale"] = rows[0]["rationale"].replace("[211:107]", "[211:210]")
                with self.assertRaises(ValueError):
                    score(report, graph)


if __name__ == "__main__":
    unittest.main()
