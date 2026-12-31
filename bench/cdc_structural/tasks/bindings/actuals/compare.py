"""Score the graph and CDC report separately against the proc pin labels."""

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.score import route_pairs, score
from bench.cdc_structural.tasks.bindings.actuals.check_labels import cases, controls
from bench.cdc_structural.tasks.bindings.effects import check_labels as effects


def compare(binary, samples, options):
    result = score.route_empty()
    for case in samples:
        graph = [(s, d, role) for d, inputs in case.pin_roles.items() for s, role in inputs.items()]
        alerts = [(s, d, "absent" if role == "absent" else "raw") for s, d, role in graph]
        target = route_pairs.Case(case.family, case.name, case.rtl, alerts, graph)
        rows, net = score.analyze(binary, case.rtl, options, graph=True)
        score.add_route(result, target, rows, net)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--extended-checks", action="store_true")
    parser.add_argument("--effects", action="store_true", help="score ordered function effects and their controls")
    parser.add_argument("--json", action="store_true", help="include individual mismatches and role evidence")
    args = parser.parse_args()
    options = ["--extended-checks"] if args.extended_checks else []
    groups = (("ordered", effects.cases()), ("controls", effects.controls())) if args.effects else (
        ("pure", cases()), ("controls", controls()))
    results = {name: compare(args.binary.resolve(), samples, options) for name, samples in groups}
    if args.json:
        print(json.dumps(results, indent=2))
    else:
        for name, group in results.items():
            for view, result in group.items():
                print(name, view, {k: result[k] for k in ("labels", "tp", "fn", "fp", "tn")})
