"""Check the 46 focused Earlgrey cases and the complete observation-window population."""

import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

from evaluate import hold_result
from hold_diff import compare, index, load, population_errors

HERE = Path(__file__).resolve().parent


def reference():
    pairs = {}
    with (HERE / "cdc_audit/top-earlgrey-window.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            key = row["source"], row["dest"]
            if key in pairs or not (HERE / row["reference"] / "README.md").is_file():
                raise ValueError(f"Duplicate pair or missing reference for {key}")
            pairs[key] = row
    if len(pairs) != 46:
        raise ValueError(f"Expected 46 references, got {len(pairs)}")
    return pairs


def check_mode(report, profile):
    levels = {}
    resets = {}
    for line in profile:
        if line.startswith(("reset ", "set_case_analysis ")):
            cmd, _, path, _, value, *flags = line.split()
            name = "top_earlgrey." + path
            if cmd == "reset":
                resets[name] = {"active": int(value), "synchronous": flags == ["-sync"]}
            else:
                levels[name] = int(value)
    errors = []
    if report.get("clock_case_analysis") != levels:
        errors.append("Case levels differ from the window profile")
    if report.get("sgdc_reset_declarations") != resets:
        errors.append("Reset declarations differ from the window profile")
    return errors


def check_labels(labels, rows):
    by_pair = defaultdict(list)
    errors = []
    for r in rows:
        if not (check := r.get("hold_check")):
            continue
        key = r["source"], r["dest"]
        # hold_result selects one label by priority, which can hide conflicting evidence.
        if check.get("completion_invariant"):
            for flag in ("source_invariant", "settled_invariant", "reset_invariant", "reset_held",
                         "reset_masked", "receiver_invariant", "mode_masked", "invariant_bits"):
                if check.get(flag):
                    errors.append(f"{key} reports both completion_invariant and {flag}")
        if key in labels:
            by_pair[key].append(r)
    for key, expected in labels.items():
        if len(by_pair[key]) != 1:
            errors.append(f"{key} has {len(by_pair[key])} checks")
            continue
        row, = by_pair[key]
        result = hold_result(row)
        check = row["hold_check"]
        bits = [key[0].split(".", 1)[1] + "[" + expected["bit"] + "]"] if expected["bit"] else []
        if (result != expected["expected"] or row["category"] != expected["category"]
                or check.get("invariant_bits", []) != bits
                or (bits and (check.get("source_invariant") or check.get("reset_invariant")))):
            errors.append(f"{key} expected {expected}, found {row['category']} {result} {check.get('invariant_bits')}")
    return errors


def check_budget(transitions):
    errors = []
    for row in transitions:
        if any(row["before" + s] != row["after" + s] for s in ("", "_rule", "_category")):
            errors.append(f"Window result differs between budgets for {row['source']} -> {row['dest']}")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("window", type=Path)
    parser.add_argument("--default-window", type=Path, help="same window without extra steps")
    args = parser.parse_args()
    before, counts = load(args.baseline, strict=True)
    report = json.loads(args.window.read_bytes())
    rows = report["crossings"]
    profile = (HERE / "cdc_audit/top-earlgrey-window.sgdc").read_text().splitlines()
    after = Counter((r["source"], r["dest"]) for r in rows)
    current = index(rows)
    transitions = list(compare(before, current))
    errors = population_errors(counts, after, transitions)
    if len(rows) != 172220 or len(transitions) != 2799:
        errors.append(f"Unexpected population of {len(rows)} rows and {len(transitions)} pairs")
    errors.extend(check_mode(report, profile))
    labels = reference()
    errors.extend(check_labels(labels, rows))
    results = Counter(r["after"] for r in transitions)
    print(f"{len(rows)} raw rows, {len(transitions)} checks", dict(sorted(results.items())))
    if any(results[k] for k in ("unproven", "conditional", "other", "violated")):
        errors.append("The conditional regression contains open checks or violations")
    if args.default_window:
        del report, rows
        default = json.loads(args.default_window.read_bytes())
        errors.extend(check_mode(default, profile))
        rows = default["crossings"]
        errors.extend(check_labels(labels, rows))
        counts = Counter((r["source"], r["dest"]) for r in rows)
        retries = list(compare(index(rows), current))
        errors.extend(population_errors(counts, after, retries))
        errors.extend(check_budget(retries))
    if errors:
        parser.error("\n".join(errors))
    print(f"All {len(labels)} focused results match their expected scope and structural category.")


if __name__ == "__main__":
    main()
