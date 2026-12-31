"""Compare one svlens executable with frozen correlated-selector labels."""

import argparse
import csv
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[6]))
from bench.cdc_structural.score import score as scorer
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import FIELDS
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.designs import cases


def fixtures():
    suite = list(cases())
    with Path(__file__).with_name("labels.csv").open(newline="") as stream:
        if list(csv.reader(stream)) != [list(FIELDS)] + [list(row) for case in suite for row in case.labels]:
            raise ValueError("labels.csv and selector cases disagree")
    return suite


def measure(suite, analyze):
    result = scorer.route_empty()
    limited = []
    for sample in suite:
        alerts = [(s, d, alert) for _, s, d, _, _, _, alert in sample.labels]
        graph = [(s, d, role) for _, s, d, _, _, role, _ in sample.labels]
        case = scorer.route_pairs.Case("correlated", sample.name, sample.rtl, alerts, graph)
        rows, network = analyze(case.rtl)
        if network.limited or any(row["rule"].startswith("Setup_") for row in rows):
            limited.append(case.name)
        scorer.add_route(result, case, rows, network)
    return {**result, "limited": limited}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("svlens", type=Path)
    parser.add_argument("--save", type=Path, help="Write full JSON evidence to this file")
    parser.add_argument("--strict", action="store_true", help="Fail on label discrepancies or limited analysis")
    parser.add_argument("--extended-checks", action="store_true")
    parser.add_argument("--deep-tasks", action="store_true")
    args = parser.parse_args()
    options = ["--network-json"]
    if args.extended_checks:
        options.append("--extended-checks")
    if args.deep_tasks:
        options.append("--deep-tasks")
    result = measure(fixtures(), lambda rtl: scorer.analyze(args.svlens.resolve(), rtl, options, graph=True))
    if args.save:
        args.save.write_text(json.dumps(result, indent=2) + "\n")
    fields = ("labels", "tp", "fn", "fp", "tn", "missing", "extra", "wrong_role", "verified")
    summary = {k: {s: result[k][s] for s in fields if s in result[k]} for k in ("alerts", "graph")}
    print(json.dumps({**summary, "limited": result["limited"]}, indent=2))
    if args.strict and (result["limited"] or result["alerts"]["evidence"] or result["graph"]["evidence"]):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
