"""Score an Earlgrey CDC network against independent instruction cache write pins."""

import argparse
import json
import sys
from collections import Counter
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.icache_write.labels import DEPTH, LINE, inventory

WIDTH = LINE * DEPTH
ROW_MASK = (1 << LINE) - 1
REPEAT = ((1 << WIDTH) - 1) // ROW_MASK
Pair = tuple[str, str]
Observed = dict[Pair, tuple[str, list[int]]]


def all_rows(mask):
    return mask * REPEAT


def port(mask):
    # Fold 256 memory rows onto one port. Score individual rows separately.
    rows = DEPTH
    while rows > 1:
        rows //= 2
        mask |= mask >> (rows * LINE)
    return mask & ROW_MASK


def data_bits(mapping):
    entries = [mapping[k] for k in ("primary", "alternate") if k in mapping] + mapping.get("more", [])
    if not entries or type(mapping["count"]) is not int or len(entries) != mapping["count"]:
        raise ValueError("Incomplete bit map")
    masks = [0] * 32
    for lane in entries:
        lo, hi = lane["source"]
        start, end = lane["dest"]
        kind = lane["kind"]
        aligned = lane.get("aligned", kind == "aligned")
        if (kind not in ("control", "aligned", "broadcast", "dependency")
                or not all(type(x) is int for x in (lo, hi, start, end))
                or not (0 <= lo < hi <= 32 and 0 <= start < end <= WIDTH)
                or type(aligned) is not bool or (kind == "aligned" and not aligned)
                or (kind == "broadcast" and hi - lo != 1)
                or (aligned and (kind in ("dependency", "broadcast") or hi - lo != end - start))):
            raise ValueError("Invalid instruction cache lane")
        if kind == "control":
            continue
        if aligned:
            for i in range(lo, hi):
                masks[i] |= 1 << (start + i - lo)
        else:
            bits = (1 << end) - (1 << start)
            for i in range(lo, hi):
                masks[i] |= bits
    return masks


def read(graph) -> Observed:
    truth = inventory()
    expected = {src: 32 for src, _ in truth} | {dst: WIDTH for _, dst in truth}
    names = []
    seen = set()
    for node in graph["nodes"]:
        name = node["name"]
        names.append(name)
        if name in expected:
            if name in seen or node["width"] != expected[name]:
                raise ValueError(f"Ambiguous or wrong-width node {name}")
            seen.add(name)
    actual: Observed = {}
    for edge, ref in zip(graph["edges"], graph["edge_bits"], strict=True):
        a, b, flags = edge[:3]
        if any(type(i) is not int or not 0 <= i < len(names) for i in (a, b)):
            raise ValueError("Invalid FF index")
        pair = names[a], names[b]
        if pair not in truth:
            continue
        if pair in actual or type(flags) is not int:
            raise ValueError(f"Duplicate or malformed edge {pair}")
        if ref is None:
            actual[pair] = ("unmapped", [0] * 32)
        elif type(ref) is not int or not 0 <= ref < len(graph["bit_maps"]):
            raise ValueError("Invalid bit map reference")
        else:
            status = "partial" if flags & 64 else "full"
            actual[pair] = (status, data_bits(graph["bit_maps"][ref]))
    for pair in truth.keys() - actual.keys():
        actual[pair] = ("missing", [0] * 32)
    return actual


def load(path):
    return read({k: v for k, v in columns(path) if k in ("nodes", "edges", "edge_bits", "bit_maps")})


def counts(actual, expected):
    hits = extras = positives = 0
    examples = {}
    for i, (mask, ground) in enumerate(zip(actual, expected, strict=True)):
        hits += (mask & ground).bit_count()
        extras += (mask & ~ground).bit_count()
        positives += ground.bit_count()
        for kind, diff in (("extra", mask & ~ground), ("missing", ground & ~mask)):
            if diff and kind not in examples:
                offset = (diff & -diff).bit_length() - 1
                row, lane = divmod(offset, LINE)
                examples[kind] = {"source_offset": i, "row": row, "write_lane": lane}
    return Counter(tp=hits, fp=extras, fn=positives - hits), examples


def score(actual: Observed):
    states, ports, storage = Counter(), Counter(), Counter()
    issues = []
    for key, expected in inventory().items():
        state, masks = actual[key]
        states[state] += 1
        pins, _ = counts(map(port, masks), expected)
        pins["tn"] = 32 * LINE - pins.total()
        ports.update(pins)
        bits, examples = counts(masks, map(all_rows, expected))
        bits["tn"] = 32 * WIDTH - bits.total()
        storage.update(bits)
        if state != "full" or examples:
            issues.append({"source": key[0], "dest": key[1], "status": state, **examples})
    return {"status": states, "port": ports, "storage": storage, "issues": issues}


def exact(result):
    return not result["issues"]


def changes(before: Observed, after: Observed):
    """Compare both the union of port lanes and the expanded storage offsets."""
    restored = 0
    result = {k: {"port": Counter(), "storage": Counter()} for k in ("added", "removed")}
    for key, expected in inventory().items():
        old_state, old = before[key]
        new_state, new = after[key]
        restored += int(old_state == "partial" and new_state == "full")
        for k, x, y in (("added", new, old), ("removed", old, new)):
            for i, want in enumerate(expected):
                for name, bits, ground in (("port", port(x[i]) & ~port(y[i]), want),
                                           ("storage", x[i] & ~y[i], all_rows(want))):
                    result[k][name].update(tp=(bits & ground).bit_count(), fp=(bits & ~ground).bit_count())
    return {"restored": restored, **result}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("network", type=Path, help="cdc_network.json or cdc_report.html")
    parser.add_argument("--before", type=Path, help="An earlier report for the same RTL and constraints")
    parser.add_argument("--strict", action="store_true", help="Require every expected DATA mapping in the current report")
    args = parser.parse_args()
    try:
        current = load(args.network)
        result = score(current)
        if args.before:
            prior = load(args.before)
            result["before"] = score(prior)
            result["changes"] = changes(prior, current)
    except (LookupError, OSError, TypeError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(result))
    if args.strict and not exact(result):
        raise SystemExit(1)
