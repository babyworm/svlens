"""Check exact FF-pair coverage against the independent Earlgrey extractors."""

import argparse
import csv
import json
from collections import Counter, defaultdict
from pathlib import Path

from evaluate import hold_result

FILES = {
    "spi": "discovery/endpoints.csv",
    "plic": "plic/endpoints.csv",
    "pwm": "pwm/bits.csv",
    "pwrmgr": "formal/pairs.csv",
}


def reference(inputs):
    pairs = {}
    for group, row in inputs:
        src = row["source"]
        key = group, src, row["dest"]
        same = False
        if group in ("plic", "gateway"):
            flag = str(row["same_clock_net"])
            if flag not in ("True", "False"):
                raise ValueError(f"Invalid clock match for {key}")
            same = flag == "True"
        expected = "same_net" if same else "connected"
        if pairs.setdefault(key, expected) != expected:
            raise ValueError(f"Conflicting labels for {key}")
        if group == "spi":
            control = group, src, row["control_dest"]
            if pairs.setdefault(control, "disjoint") != "disjoint":
                raise ValueError(f"Conflicting labels for {control}")
    return pairs


def check_population(pairs, gateway=False):
    # These counts describe the pinned RTL only. No checker result can
    # shorten the list of FF pairs against which any report is scored.
    expected = {
        ("spi", "connected"): 256,
        ("spi", "disjoint"): 256,
        ("plic", "connected"): 135,
        ("plic", "same_net"): 25,
        ("pwm", "connected"): 57,
        ("pwrmgr", "connected"): 12,
    }
    if gateway:
        expected["gateway", "connected"] = 270
        expected["gateway", "same_net"] = 50
    counts = Counter((key[0], label) for key, label in pairs.items())
    if counts != expected:
        raise ValueError(f"Unexpected Earlgrey reference population {counts}")


def observe(pairs, crossings):
    targets = {(src, dst) for _, src, dst in pairs}
    sources, dests = set(), set()
    matches = defaultdict(list)
    for row in crossings:
        key = row["source"], row["dest"]
        sources.add(key[0])
        dests.add(key[1])
        if key in targets:
            matches[key].append(row)
    for (group, src, dst), expected in pairs.items():
        rows = matches[src, dst]
        hold = hold_result(rows[0]) if len(rows) == 1 else ""
        direct = bool(rows[0].get("direct_capture")) if len(rows) == 1 else ""
        if expected == "same_net":
            result = expected
        elif len(rows) > 1:
            result = "ambiguous"
        elif expected == "connected":
            result = "miss" if not rows else "excluded" if hold == "no_path" else "hit"
        elif rows:
            # A structural candidate with a no-path proof is a distinct outcome.
            result = "ruled_out" if hold == "no_path" else "extra"
        else:
            result = "absent" if src in sources and dst in dests else "unknown"
        yield {
            "group": group,
            "source": src,
            "dest": dst,
            "expected": expected,
            "result": result,
            "matches": len(rows),
            "direct_capture": direct,
            "hold": hold,
        }


def inputs(root, gateway=False):
    files = dict(FILES)
    if gateway:
        files["gateway"] = "gateway/endpoints.csv"
    for group, path in files.items():
        with (root / path).open(newline="") as f:
            rows = list(csv.DictReader(f))
        if not rows:
            raise ValueError(f"Empty reference file {path}")
        for row in rows:
            yield group, row


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("root", type=Path)
    cli.add_argument("report", type=Path)
    cli.add_argument("--csv", required=True, type=Path)
    cli.add_argument(
        "--gateway", action="store_true", help="include PLIC pending and active state"
    )
    args = cli.parse_args()
    pairs = reference(inputs(args.root, args.gateway))
    check_population(pairs, args.gateway)
    rows = list(observe(pairs, json.loads(args.report.read_bytes())["crossings"]))
    with args.csv.open("w", newline="") as f:
        writer = csv.DictWriter(f, list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    for key, n in sorted(Counter((r["group"], r["result"]) for r in rows).items()):
        print(*key, n)


if __name__ == "__main__":
    main()
