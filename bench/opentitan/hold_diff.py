"""Compare payload checks by exact FF endpoints, independent of row order."""

import argparse
import csv
import json
from collections import Counter
from pathlib import Path

from evaluate import hold_result

STOP_FIELDS = ("kind", "phase", "limit", "budget", "spent", "requested", "tracked_bits", "peak_rings")


def index(rows, *, stops=None):
    # Keep only the projection, so the full chip reports do not coexist in memory.
    found = {}
    for row in rows:
        key = row["source"], row["dest"]
        kind = hold_result(row)
        if kind == "no_check" and row.get("direct_capture"):
            kind = "direct"
        # Other rules may report the same pair without evaluating the transfer.
        if kind == "no_check":
            # A missing hold can still have a structural finding. Attribute
            # it only if all raw rows agree, independent of report order.
            raw = ("no_check", "", row.get("rule", ""), row.get("category", ""))
            previous = found.setdefault(key, raw)
            if previous[0] == "no_check" and previous != raw:
                found[key] = ("no_check", "", "", "")
            continue
        if key in found and found[key][0] != "no_check":
            found[key] = ("ambiguous", "", "", "")
            continue
        check = row.get("hold_check") or {}
        # A retry can hit a different limit. Keep all fields from the same attempt.
        resource = check.get("resource_limit")
        stop = resource or check.get("step_limit") or {}
        if stops is not None and kind == "unproven" and stop:
            stops[key] = {field: stop.get(field, "") for field in STOP_FIELDS}
            if not resource:
                stops[key].update(kind="steps", limit=stop.get("budget", ""))
        found[key] = kind, stop.get("phase", ""), row["rule"], row["category"]
    return found


def compare(before, after):
    absent = ("missing", "", "", "")
    for src, dst in sorted(before.keys() | after.keys()):
        left = before.get((src, dst), absent)
        right = after.get((src, dst), absent)
        if {left[0], right[0]} <= {"no_check", "missing"}:
            continue
        yield {
            "source": src,
            "dest": dst,
            "before": left[0],
            "after": right[0],
            "before_phase": left[1],
            "after_phase": right[1],
            "before_rule": left[2],
            "after_rule": right[2],
            "before_category": left[3],
            "after_category": right[3],
        }


def write_stops(path, rows, before, after):
    fields = ["source", "dest", "before", "after"]
    sides = (("before", before), ("after", after))
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields + [
            f"{side}_{field}" for side, _ in sides for field in STOP_FIELDS
        ])
        writer.writeheader()
        for row in rows:
            if "unproven" not in (row["before"], row["after"]):
                continue
            key = row["source"], row["dest"]
            record = {k: row[k] for k in fields}
            for side, stops in sides:
                if row[side] == "unproven":
                    record.update({f"{side}_{k}": v for k, v in stops.get(key, {}).items()})
            writer.writerow(record)


def population_errors(before, after, transitions):
    """Strict mode catches disappearing rows even outside the checked subset."""
    errors = []
    if before != after:
        lost = sum((before - after).values())
        added = sum((after - before).values())
        errors.append(f"raw endpoint rows lost {lost}, added {added}")
    for side in ("before", "after"):
        invalid = Counter(r[side] for r in transitions if r[side] in {"missing", "no_check", "ambiguous"})
        if invalid:
            errors.append(f"{side} checks {dict(sorted(invalid.items()))}")
    return errors


def check_removal(before, after, pins):
    levels, resets = before
    expected = {name: value for name, value in levels.items() if name not in pins}
    if set(pins) - levels.keys() or after != (expected, resets):
        raise ValueError("Expected only the specified case removals with identical reset declarations")


def validate_ablation(report, mode):
    def level(value):
        # JSON true compares equal to 1 in Python.
        return type(value) is int and value in (0, 1)

    versions = report.get("version"), report.get("tool_version")
    if not all(isinstance(v, str) and v.strip() for v in versions):
        raise ValueError("Missing schema or tool version")
    levels, resets = mode
    if not isinstance(levels, dict) or not all(level(v) for v in levels.values()):
        raise ValueError("Expected binary case levels")
    if not isinstance(resets, dict) or not all(
        isinstance(r, dict) and level(r.get("active")) and isinstance(r.get("synchronous"), bool)
        for r in resets.values()
    ):
        raise ValueError("Invalid SGDC reset declarations")
    for row in report["crossings"]:
        check = row.get("hold_check")
        if check is not None and (not isinstance(check, dict)
                                  or check.get("status") not in ("unproven", "conditional", "violated", "proven")):
            raise ValueError("Invalid hold status in case-removal experiment")
    return versions


def load_with_mode(path, strict, *, ablation=False, stops=None):
    report = json.loads(path.read_bytes())
    rows = report["crossings"]
    counts = Counter((r["source"], r["dest"]) for r in rows) if strict else None
    mode = report.get("clock_case_analysis", {}), report.get("sgdc_reset_declarations", {})
    versions = validate_ablation(report, mode) if ablation else None
    return index(rows, stops=stops), counts, mode, versions


def load(path, strict):
    return load_with_mode(path, strict)[:2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("--stops-csv", type=Path,
                        help="export final data-hold limits for pairs unproven in either report")
    parser.add_argument(
        "--require-same-pairs", action="store_true",
        help="fail on changes in raw endpoint multiplicity or missing, new or ambiguous checks",
    )
    parser.add_argument("--without-case", action="append", metavar="PIN",
                        help="require exactly these case levels removed, same reset declarations and pairs")
    args = parser.parse_args()
    if args.stops_csv and args.stops_csv.resolve() in {p.resolve() for p in (args.csv, args.before, args.after)}:
        parser.error("--stops-csv must be separate from --csv and both reports")
    old_stops, new_stops = ({}, {}) if args.stops_csv else (None, None)
    ablation = bool(args.without_case)
    strict = args.require_same_pairs or ablation
    try:
        old, before, mode, versions = load_with_mode(args.before, strict, ablation=ablation, stops=old_stops)
        new, after, other, current = load_with_mode(args.after, strict, ablation=ablation, stops=new_stops)
        if ablation:
            if versions != current:
                raise ValueError("Case removal requires identical schema and tool versions")
            check_removal(mode, other, args.without_case)
    except ValueError as error:
        parser.error(str(error))
    rows = list(compare(old, new))
    if not rows:
        parser.error("neither report contains payload checks")
    with args.csv.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    if args.stops_csv:
        write_stops(args.stops_csv, rows, old_stops, new_stops)
    if before is not None and after is not None:
        errors = population_errors(before, after, rows)
        if errors:
            parser.error(", ".join(errors))
        print(f"matched {sum(before.values())} raw rows and {len(rows)} payload pairs")
    for (a, b), count in sorted(
        Counter((r["before"], r["after"]) for r in rows).items()
    ):
        print(a, "->", b, count)
    for side in ("before", "after"):
        phases = Counter(
            r[side + "_phase"] or "no_step_limit" for r in rows if r[side] == "unproven"
        )
        print(side, "unproven", sum(phases.values()), dict(sorted(phases.items())))


if __name__ == "__main__":
    main()
