"""Compare payload checks by exact FF endpoints, independent of row order."""

import argparse
import csv
import json
from collections import Counter
from pathlib import Path

from evaluate import hold_result


def index(rows):
    # Keep only the projection, so the full chip reports do not coexist in memory.
    found = {}
    for row in rows:
        key = row["source"], row["dest"]
        kind = hold_result(row)
        if kind == "no_check" and row.get("direct_capture"):
            kind = "direct"
        # Other rules may report the same pair without evaluating the transfer.
        if kind == "no_check":
            found.setdefault(key, ("no_check", "", "", ""))
            continue
        if key in found and found[key][0] != "no_check":
            found[key] = ("ambiguous", "", "", "")
            continue
        check = row.get("hold_check") or {}
        phase = check.get("step_limit", {}).get("phase", "")
        found[key] = kind, phase, row["rule"], row["category"]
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--csv", type=Path, required=True)
    args = parser.parse_args()
    old, new = (
        index(json.loads(path.read_bytes())["crossings"])
        for path in (args.before, args.after)
    )
    rows = list(compare(old, new))
    if not rows:
        parser.error("neither report contains payload checks")
    with args.csv.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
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
