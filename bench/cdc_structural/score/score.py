"""Compare one svlens executable to fixed asynchronous FF-pair labels."""

import argparse
import csv
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "routes"))
from check_readers import readers
from check_stages import stages
from check_wide import designs

if __package__:
    from . import route_pairs
else:
    import route_pairs

ALERT = {"VIOLATION", "CAUTION"}
SEVERITY = {"INFO": "info", "VIOLATION": "high", "CAUTION": "medium"}
# These are the structural policies of the fixtures. A mask permits
# either silence or an INFO exclusion. An absent edge expects silence.
POLICY = {
    "absent": (None, None, None),
    "masked": (None, None, None),
    "copy": ("INFO", "Ac_cdc01", "two_ff"),
    "raw": ("VIOLATION", "Ac_cdc01", "none"),
    "mixed": ("VIOLATION", "Ac_cdc01", "none"),
    "control": ("VIOLATION", "Ac_cdc01", "none"),
    "logic": ("CAUTION", "Ac_cdc02", "two_ff"),
    "join": ("CAUTION", "Ac_cdc03", "two_ff"),
    "tap": ("VIOLATION", "Ac_cdc05", "two_ff"),
    "depth2": ("VIOLATION", "Ac_cdc04", "two_ff"),
    "depth3": ("CAUTION", "Ac_cdc04", "three_ff"),
}


def table(name):
    with (ROOT / name).open(newline="") as file:
        return list(csv.DictReader(file))


def cases():
    clocks = ["--sdc", ROOT / "clocks.sdc"]
    for name in ("counts", "reductions"):
        labels = [(src, row["capture"], {"0": "masked", "1": "raw"}[row[src]])
                  for row in table(name + "/labels.csv") for src in ("lo_q", "hi_q")]
        yield name, "lanes", (ROOT / name / "lanes.sv").read_text(), clocks, labels

    for form in ("lanes", "nested", "named", "output", "locals"):
        name = "tasks/" + form
        rtl = (ROOT / (name + ".sv")).read_text()
        for row in table("tasks/labels.csv" if form == "lanes" else name + ".csv"):
            mode = row["mode"]
            args = [*clocks, "-G", "MODE=" + mode]
            if form == "locals":
                labels = [("src", dest, {"side": "absent", "src": role}[row[dest]])
                          for dest, role in (("first", "copy"), ("raw", "raw"))]
                yield name, mode, rtl, args, labels
            else:
                for depth, role in (("1", "raw"), ("2", "copy")):
                    label = {"side": "absent", "src": role}[row["driver"]]
                    yield name, f"{mode}-{depth}", rtl, [*args, "-G", "STAGES=" + depth], [("src", "first", label)]
    labels = [("src", r["target"], "raw" if r["driver"] == "src" else "masked")
              for r in table("tasks/masks.csv") if r["driver"] in ("0", "1", "src")]
    yield "tasks/masks", "masks", (ROOT / "tasks/masks.sv").read_text(), clocks, labels

    labels = [(r["launch"], r["first"], r["role"]) for r in table("routes/bypass.csv")]
    yield "routes/bypass", "bypass", (ROOT / "routes/bypass.sv").read_text(), [], labels
    for name, rtl, roles in designs():
        yield "routes/wide", name, rtl, [], [(s, "first_q", role) for s, role in roles.items()]
    for name, rtl, role in readers():
        yield "routes/readers", name, rtl, [], [("s", "f", role)]
    for name, rtl, _, depth in stages():
        yield "routes/stages", name, rtl, ["--sync-stages", "3"], [("launch_q", "first_q", f"depth{depth}")]


def empty():
    fields = ("missing", "extra", "omitted", "alert_as_info", "missing_info", "unexpected_info",
              "wrong_rule", "wrong_category", "wrong_sync", "wrong_depth", "duplicates", "unexpected")
    return {"unit": "async_ff_pair", "labels": 0, "tp": 0, "fn": 0, "fp": 0, "tn": 0,
            **{key: [] for key in fields}, "evidence": {}}


def route_empty():
    return {"alerts": {**empty(), "wrong_severity": [], "observed": Counter()}, "graph": route_pairs.empty()}


def add_route(result, case, rows, net, *, deep_tasks=False):
    add(result["alerts"], case.name, case.alerts, rows)
    route_pairs.add(result["graph"], case, rows, net)
    if case.notice:
        task, kind, limit = case.notice
        expected = [("top." + task, "INFO", {"kind": kind, "limit": limit})] if limit and not deep_tasks else []
        seen = [(r["source"], r["category"], r.get("task_limit")) for r in rows if r["rule"] == "Setup_task"]
        result.setdefault("coverage", {})[case.name] = {
            "expected": expected,
            "observed": seen,
            "match": seen == expected,
        }


def stage_empty():
    return {"designs": 0, "views": defaultdict(route_empty), "differences": {}}


def add_stages(report, case, rows, net):
    if case.stages is None:
        return
    report["designs"] += 1
    for stage, variant in route_pairs.stage_cases(case):
        add_route(report["views"][stage], variant, rows, net)
    for src, dst, _ in case.graph:
        roles = {stage: labels[dst][src] for stage, labels in case.stages.items()}
        if len(set(roles.values())) == 1:
            continue
        pair = "top." + src, "top." + dst
        key = f"{case.name}:{pair[0]}->{pair[1]}"
        graph = route_pairs.observe(net).get(pair, [])
        alerts = [row["category"] for row in rows
                  if row["rule"].startswith("Ac_cdc") and (row["source"], row["dest"]) == pair]
        report["differences"][key] = {
            "family": case.family, "roles": roles, "categories": alerts,
            "graph_roles": [edge["role"] for edge in graph],
        }


def add(result, case, labels, rows):
    expected = {("top." + s, "top." + d): role for s, d, role in labels}
    if not expected or len(expected) != len(labels):
        raise ValueError(f"{case}: empty or duplicate reference pairs")
    actual = defaultdict(list)
    for row in rows:
        if not row["rule"].startswith("Ac_cdc"):
            continue
        if row["category"] not in ALERT | {"INFO"}:
            raise ValueError(f"unexpected Ac_cdc category {row['category']}")
        # The task fixtures declare first and raw in top. A generated
        # always block can add one unnamed scope to the reported writer.
        dest = re.sub(r"^top\.genblk\d+\.(?=first$|raw$)", "top.", row["dest"])
        item = (row["category"], row["rule"], row["sync_type"], row.get("sync_stages"))
        if "wrong_severity" in result:
            item += (row["severity"],)
            result["observed"]["/".join((row["rule"], row["category"], row["severity"]))] += 1
        actual[row["source"], dest].append(item)

    for pair in sorted(expected.keys() | actual.keys()):
        key = f"{case}:{pair[0]}->{pair[1]}"
        seen = actual[pair]
        role = expected.get(pair)
        issues = []
        if len(seen) > 1:
            issues.append("duplicates")
        if role is None:
            issues.append("unexpected")
        else:
            category, rule, sync = POLICY[role]
            positive = category in ALERT
            alert = any(entry[0] in ALERT for entry in seen)
            result["labels"] += 1
            outcome = ("tp" if alert else "fn") if positive else ("fp" if alert else "tn")
            result[outcome] += 1
            if positive != alert:
                issues.append("missing" if positive else "extra")
            if category and not seen:
                issues.append("omitted")
            info = any(entry[0] == "INFO" for entry in seen)
            if positive and not alert and info:
                issues.append("alert_as_info")
            if role == "copy" and not info:
                issues.append("missing_info")
            if role == "absent" and info:
                issues.append("unexpected_info")
            if rule and seen:
                for field, value, i in (("wrong_rule", rule, 1), ("wrong_category", category, 0),
                                        ("wrong_sync", sync, 2)):
                    if any(entry[i] != value for entry in seen):
                        issues.append(field)
                if role.startswith("depth") and any(entry[3] != int(role[-1]) for entry in seen):
                    issues.append("wrong_depth")
                if "wrong_severity" in result and any(entry[4] != SEVERITY[category] for entry in seen):
                    issues.append("wrong_severity")
        if issues:
            result["evidence"][key] = {"expected": role, "observed": seen}
            for field in issues:
                result[field].append(key)


def analyze(binary, rtl, options, graph=False):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        standalone = "--network-json" in options
        fmt = "all" if graph and not standalone else "json"
        cmd = [binary, "cdc", "--top", "top", "top.sv", "--strict", "--format", fmt, "-o", ".", "-q", *options]
        run = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, timeout=300, check=False)
        report = Path(tmp, "cdc_report.json")
        if run.returncode not in range(255) or not report.is_file():
            raise RuntimeError(f"analysis failed (exit {run.returncode}): {run.stderr}")
        data = json.loads(report.read_text())
        counts = data["summary"]
        if run.returncode != min(254, counts["violations"] + counts["cautions"]):
            raise RuntimeError("strict exit code disagrees with summary")
        if not isinstance(data["crossings"], list):
            raise TypeError("expected a list of crossings")
        if graph:
            path = Path(tmp, "cdc_network.json" if standalone else "cdc_report.html")
            return data["crossings"], route_pairs.Network(path)
        return data["crossings"]


def rates(data):
    pos, neg = data["tp"] + data["fn"], data["tn"] + data["fp"]
    data["recall"] = data["tp"] / pos if pos else None
    data["fpr"] = data["fp"] / neg if neg else None


def summarize_routes(results, title, summary):
    print(title, "alerts TP FN FP TN graph TP FN FP TN verified wrong_role", file=summary)
    for name, result in results.items():
        scores = []
        for view in ("alerts", "graph"):
            rates(result[view])
            scores.extend(result[view][k] for k in ("labels", "tp", "fn", "fp", "tn"))
        print(name, *scores, result["graph"]["verified"], len(result["graph"]["wrong_role"]), file=summary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("svlens", type=Path)
    parser.add_argument("--extended-checks", action="store_true")
    parser.add_argument("--deep-tasks", action="store_true", help="Use larger automatic task expansion limits")
    parser.add_argument("--network-json", action="store_true", help="Read the standalone graph for route cases")
    parser.add_argument("--json", type=Path, help="write JSON here instead of stdout")
    args = parser.parse_args()
    binary = args.svlens.resolve(strict=True)
    profile = ["--extended-checks"] if args.extended_checks else []
    if args.deep_tasks:
        profile.append("--deep-tasks")
    datasets = defaultdict(empty)
    seen = set()
    for family, case, rtl, options, labels in cases():
        if (family, case) in seen:
            raise ValueError(f"Repeated design {family}/{case}")
        seen.add((family, case))
        try:
            rows = analyze(binary, rtl, [*options, *profile])
            add(datasets[family], case, labels, rows)
        except Exception as error:
            raise RuntimeError(f"{family}/{case}: {error}") from error
    summary = sys.stdout if args.json else sys.stderr
    print("dataset labels TP FN FP TN wrong_rule omitted", file=summary)
    for family, data in datasets.items():
        rates(data)
        print(family, *(data[k] for k in ("labels", "tp", "fn", "fp", "tn")),
              len(data["wrong_rule"]), len(data["omitted"]), file=summary)
    routes = defaultdict(route_empty)
    comparison = stage_empty()
    options = profile.copy()
    if args.network_json:
        options.append("--network-json")
    for case in route_pairs.cases():
        if (case.family, case.name) in seen:
            raise ValueError(f"Repeated design {case.family}/{case.name}")
        seen.add((case.family, case.name))
        try:
            rows, net = analyze(binary, case.rtl, options, graph=True)
            add_route(routes[case.family], case, rows, net, deep_tasks=args.deep_tasks)
            add_stages(comparison, case, rows, net)
        except Exception as error:
            raise RuntimeError(f"{case.family}/{case.name}: {error}") from error
    summarize_routes(routes, "dataset", summary)
    summarize_routes({"reference " + k: v for k, v in comparison["views"].items()}, "reference stage", summary)
    report = json.dumps(
        {
            "tool": binary.name,
            "sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
            "extended_checks": args.extended_checks,
            "deep_tasks": args.deep_tasks,
            "datasets": datasets,
            "routes": routes,
            "stage_comparison": comparison,
        },
        indent=2,
    )
    if args.json:
        args.json.write_text(report + "\n")
    else:
        print(report)


if __name__ == "__main__":
    main()
