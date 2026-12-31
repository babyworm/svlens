"""Score local OpenTitan Earlgrey request/grant dependencies in a full conn report."""

import argparse
import csv
import json
import sys
from collections import Counter, defaultdict
from itertools import product
from pathlib import Path
from typing import NamedTuple

if __package__:
    from .arbiter_score import bit_evidence
else:
    from arbiter_score import bit_evidence

HERE = Path(__file__).resolve().parent


class Slot(NamedTuple):
    s1n: int
    device: int
    sm1: int
    host: int
    hosts: int
    device_depth: int

    @property
    def path(self):
        return f"top_earlgrey.u_xbar_main.u_s1n_{self.s1n}.gen_dfifo[{self.device}].fifo_d"


def slots():
    with (HERE / "earlgrey_slots.csv").open(newline="") as file:
        rows = [Slot(**{k: int(v) for k, v in line.items()}) for line in csv.DictReader(file)]
    groups = defaultdict(list)
    for slot in rows:
        groups[slot.sm1].append(slot)
    if len({s.path for s in rows}) != 41 or len(rows) != 41:
        raise ValueError("Expected 41 unique device slots")
    if Counter((s.hosts, s.device_depth) for s in rows) != {(2, 0): 6, (2, 2): 26, (3, 0): 9}:
        raise ValueError("Unexpected socket configurations")
    for group in groups.values():
        if sorted(p.host for p in group) != list(range(len(group))) or any(
            p.hosts != len(group) or p.device_depth != group[0].device_depth for p in group
        ):
            raise ValueError("Incomplete socket membership")
    return rows


def score(rows):
    ports = slots()
    sources = {s.path + ".tl_d_o[106:0]": s for s in ports}
    dests = {s.path + ".tl_d_i[65:0]": s for s in ports}
    universe = set(product(ports, repeat=2))
    expected = {(a, b) for a, b in universe if a.sm1 == b.sm1}
    hits, positional, selectors, direct, other = set(), set(), set(), set(), set()
    claims = Counter()
    for row in rows:
        if row["source"] not in sources or row["dest"] not in dests:
            continue
        pair = sources[row["source"]], dests[row["dest"]]
        exact = bit_evidence(row)
        if exact is None:
            # These wide TL-UL ports can also carry unrelated dependencies.
            other.add(pair)
            continue
        hits.add(pair)
        if row["kind"] == "direct":
            direct.add(pair)
        elif row["kind"] != "approximate":
            raise ValueError(f"Unexpected edge kind for {pair}")
        elif exact:
            (selectors if "selector_bits" in row else positional).add(pair)
        claims[pair, json.dumps(row, sort_keys=True)] += 1

    def metrics(scope):
        positives = expected & scope
        return {
            "pairs": len(scope),
            "tp": len(positives & hits),
            "fn": len(positives - hits),
            "fp": len(scope & (hits - expected)),
            "tn": len(scope - expected - hits),
            "bit_specific_tp": len(positives & (selectors | positional)),
            "positional_tp": len(positives & positional),
            "selector_tp": len(positives & selectors),
            "both_tp": len(positives & positional & selectors),
        }

    def paths(pairs):
        return [[a.path + ".tl_d_o", b.path + ".tl_d_i"] for a, b in sorted(pairs)]

    return {
        "total": metrics(universe),
        "by_hosts": {str(n): metrics({p for p in universe if p[1].hosts == n}) for n in (2, 3)},
        "by_socket": {
            f"u_sm1_{n}": metrics({p for p in universe if p[1].sm1 == n})
            for n in sorted({s.sm1 for s in ports})
        },
        "missing": paths(expected - hits),
        "extra": paths(hits - expected),
        "inexact": paths((expected & hits) - positional - selectors),
        "duplicates": paths({pair for (pair, _), n in claims.items() if n > 1}),
        "direct_claims": paths(direct),
        "other_bits": paths(other),
    }


if __name__ == "__main__":
    # Reuse the streaming reader to avoid loading the chip graph twice.
    sys.path.insert(0, str(HERE.parent))
    from array_paths.grade import read_report

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("--strict", action="store_true", help="Require the exact local arbitration model")
    args = parser.parse_args()
    result = score(read_report(args.report))
    print(json.dumps(result, indent=2))
    if args.strict and any(result[k] for k in ("missing", "extra", "inexact", "duplicates", "direct_claims")):
        raise SystemExit(1)
