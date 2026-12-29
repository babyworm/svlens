"""Score direct array paths in an Earlgrey connect_report.json against fixed RTL labels."""

import argparse
import csv
import json
import re
from collections import Counter, defaultdict
from itertools import product
from pathlib import Path

EXPECTED = Path(__file__).with_name("expected.csv")
SUFFIX = re.compile(r"\[\d+:\d+\]$")
WINDOW = "top_earlgrey.u_usbdev.u_reg.u_socket.gen_dfifo[0].fifo_d.tl_d_o"


def read_report(path):
    # Small inputs can be reformatted. Stream the CLI's indented JSON for
    # large designs to avoid building a second copy of the entire graph.
    if path.stat().st_size < 8 * 1024**2:
        data = json.loads(path.read_text())
        rows = data["connections"]
        if data["top"] != "top_earlgrey" or len(rows) != data["summary"]["connections_analyzed"]:
            raise ValueError("Unexpected top or connection count")
        yield from rows
        return
    with path.open() as stream:
        top = count = None
        for line in stream:
            if line.startswith('  "top": '):
                top = json.loads(line.split(": ", 1)[1].strip().rstrip(","))
            if line.startswith('    "connections_analyzed": '):
                count = int(line.split(": ", 1)[1].strip().rstrip(","))
            if line == '  "connections": [\n':
                break
        if top != "top_earlgrey" or count is None:
            raise ValueError("Expected unmodified svlens JSON for top_earlgrey")
        done, parts = 0, []
        for line in stream:
            if line.startswith("  ]"):
                if done == count and not parts:
                    return
                break
            parts.append(line)
            if line in ("    },\n", "    }\n"):
                done += 1
                yield json.loads("".join(parts).rstrip(",\n"))
                parts.clear()
        raise ValueError("Incomplete connections or unexpected JSON layout")


def labels():
    expected, widths = defaultdict(set), {WINDOW: 107}
    sources, sinks = defaultdict(set), defaultdict(set)
    sources["usb"].add(WINDOW)
    with EXPECTED.open(newline="") as stream:
        for row in csv.DictReader(stream):
            group, src, dst = row["family"], row["source"], row["dest"]
            sources[group].add(src)
            sinks[group].add(dst)
            for field in ("source", "dest"):
                width = int(row[field + "_width"])
                if widths.setdefault(row[field], width) != width:
                    raise ValueError("Inconsistent endpoint width")
            a, b, n = (int(row[k]) for k in ("source_low", "dest_low", "width"))
            if n <= 0 or min(a, b) < 0 or a + n > widths[src] or b + n > widths[dst]:
                raise ValueError("Invalid label range")
            bits = {(a + i, b + i) for i in range(n)}
            if not expected[src, dst].isdisjoint(bits):
                raise ValueError("Duplicate label bits")
            expected[src, dst].update(bits)
    universe = {group: set(product(sources[group], dests)) for group, dests in sinks.items()}
    if (
        len(expected) != 260
        or sum(map(len, expected.values())) != 14472
        or sum(map(len, universe.values())) != 5064
    ):
        raise ValueError("Incomplete Earlgrey label inventory")
    return expected, widths, universe


def positions(row, field, width):
    bits = row.get(field + "_bits")
    if not isinstance(bits, dict):
        return None
    low, high = bits.get("low"), bits.get("high")
    if type(low) is not int or type(high) is not int or not 0 <= low <= high < width:
        return None
    return range(low, high + 1)


def compare(rows):
    expected, widths, universe = labels()
    scope = set.union(*universe.values())
    approx, unmapped, observed = set(), set(), {}
    for row in rows:
        pair = (SUFFIX.sub("", row["source"]), SUFFIX.sub("", row["dest"]))
        if pair not in scope:
            continue
        if row["kind"] == "approximate":
            approx.add(pair)
            continue
        if row["kind"] != "direct":
            raise ValueError(f"Unknown connection kind for {pair}")
        hits = observed.setdefault(pair, Counter())
        src = positions(row, "source", widths[pair[0]])
        dst = positions(row, "dest", widths[pair[1]])
        if not src or not dst or len(src) != len(dst):
            unmapped.add(pair)
        else:
            hits.update(zip(src, dst, strict=True))

    duplicates = {p: sum(v - 1 for v in counts.values()) for p, counts in observed.items()}
    missing = {p: len(want.difference(observed.get(p, {}))) for p, want in expected.items()}
    extra = {p: len(got.keys() - expected.get(p, set())) for p, got in observed.items()}
    exact = {
        p
        for p in expected.keys() & observed.keys()
        if not (missing[p] or extra[p] or duplicates[p] or p in unmapped)
    }

    def metrics(domain):
        want = domain & expected.keys()
        found = domain & observed.keys()
        bits = sum(len(expected[p]) for p in want)
        absent = sum(missing[p] for p in want)
        return {
            "pairs": len(domain),
            "tp": len(want & found),
            "fn": len(want - found),
            "fp": len(found - want),
            "tn": len(domain - want - found),
            "exact_pairs": len(domain & exact),
            "expected_bits": bits,
            "matched_bits": bits - absent,
            "missing_bits": absent,
            "extra_bits": sum(extra[p] for p in found),
            "duplicate_bits": sum(duplicates[p] for p in found),
        }

    return {
        "total": metrics(scope),
        "families": {g: metrics(domain) for g, domain in universe.items()},
        "missing": sorted(expected.keys() - observed.keys()),
        "extra": sorted(observed.keys() - expected.keys()),
        "approximate_only": sorted(approx - observed.keys()),
        "unmapped": sorted(unmapped),
        "duplicates": sorted(p for p in duplicates if duplicates[p]),
        "inexact": sorted((expected.keys() & observed.keys()) - exact),
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument(
        "--strict", action="store_true", help="Exit 1 on missing, spurious or inexact direct paths"
    )
    args = parser.parse_args()
    result = compare(read_report(args.report))
    print(json.dumps(result, indent=2))
    if args.strict and any(result[key] for key in ("missing", "extra", "inexact")):
        raise SystemExit(1)
