"""Compare the two Earlgrey masked RAM DATA paths with a fixed pin inventory."""

import argparse
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import NamedTuple

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.masked_ram.labels import inventory


class Observed(NamedTuple):
    status: str
    data: list[int]
    control: list[int]


def decode(mapping, source_width, width):
    entries = [mapping[k] for k in ("primary", "alternate") if k in mapping] + mapping.get("more", [])
    if not entries or type(mapping["count"]) is not int or mapping["count"] != len(entries):
        raise ValueError("Incomplete bit map")
    spans = defaultdict(int)
    for lane in entries:
        lo, hi = lane["source"]
        a, b = lane["dest"]
        kind = lane["kind"]
        ctrl = kind == "control"
        aligned = lane.get("aligned", kind == "aligned")
        if (kind not in ("aligned", "broadcast", "dependency", "control")
                or any(type(x) is not int for x in (lo, hi, a, b))
                or not (0 <= lo < hi <= source_width and 0 <= a < b <= width)
                or type(aligned) is not bool or (kind == "aligned" and not aligned)
                or (kind == "broadcast" and hi != lo + 1)
                or (aligned and (kind in ("broadcast", "dependency") or hi - lo != b - a))):
            raise ValueError("Malformed RAM pin range")
        if aligned:
            for i in range(lo, hi):
                spans[i, i + 1, ctrl] |= 1 << (a + i - lo)
        else:
            spans[lo, hi, ctrl] |= (1 << b) - (1 << a)
    # Combine repeated rows before expanding a wide dependency rectangle.
    data, control = [0] * source_width, [0] * source_width
    for (lo, hi, ctrl), mask in spans.items():
        dest = control if ctrl else data
        for i in range(lo, hi):
            dest[i] |= mask
    return data, control


def read(graph):
    pairs = inventory()
    widths = {s: len(item.lanes) for (s, _), item in pairs.items()}
    memories = {d: item.ram for (_, d), item in pairs.items()}
    widths.update({d: ram.width * ram.depth for d, ram in memories.items()})
    names, seen = [], set()
    for node in graph["nodes"]:
        name = node["name"]
        names.append(name)
        if name in widths:
            if (name in seen or node["width"] != widths[name]
                    or (name in memories and node["storage_depth"] != memories[name].depth)):
                raise ValueError(f"Unexpected geometry or duplicate RAM benchmark node {name}")
            seen.add(name)
    result = {}
    decoded = {}
    for edge, ref in zip(graph["edges"], graph["edge_bits"], strict=True):
        a, b, flags = edge[:3]
        if any(type(i) is not int or not 0 <= i < len(names) for i in (a, b)):
            raise ValueError("Invalid graph endpoint")
        key = src, dest = names[a], names[b]
        if key not in pairs:
            continue
        if key in result or type(flags) is not int:
            raise ValueError(f"Duplicate or malformed edge {key}")
        size = widths[src]
        if ref is None:
            result[key] = Observed("unmapped", [0] * size, [0] * size)
            continue
        if type(ref) is not int or not 0 <= ref < len(graph["bit_maps"]):
            raise ValueError("Invalid bit map reference")
        coords = ref, size, widths[dest]
        if coords not in decoded:
            decoded[coords] = decode(graph["bit_maps"][ref], size, widths[dest])
        result[key] = Observed("partial" if flags & 64 else "full", *decoded[coords])
    for key in pairs.keys() - result.keys():
        size = widths[key[0]]
        result[key] = Observed("missing", [0] * size, [0] * size)
    return result


def load(path):
    return read({k: v for k, v in columns(path) if k in ("nodes", "edges", "edge_bits", "bit_maps")})


def counts(actual, expected, width):
    result = Counter(tp=0, fp=0, fn=0, tn=0)
    for got, want in zip(actual, expected, strict=True):
        result["tp"] += (got & want).bit_count()
        result["fp"] += (got & ~want).bit_count()
        result["fn"] += (want & ~got).bit_count()
        result["tn"] += width - (got | want).bit_count()
    return result


def examples(item, actual):
    issues = {}
    for i, (got, expected) in enumerate(zip(actual, item.lanes, strict=True)):
        want = item.ram.expand(expected)
        for kind, diff in (("missing", want & ~got), ("extra", got & ~want)):
            if diff and kind not in issues:
                row, lane = divmod((diff & -diff).bit_length() - 1, item.ram.width)
                issues[kind] = {"source_offset": i, "row": row, "write_lane": lane}
    return issues


def score(observed):
    ports, storage, status = Counter(), Counter(), Counter()
    groups = defaultdict(Counter)
    issues = []
    for key, item in inventory().items():
        ram = item.ram
        entry = observed[key]
        status[entry.status] += 1
        pins = counts(map(ram.fold, entry.data), item.lanes, ram.width)
        bits = counts(entry.data, map(ram.expand, item.lanes), ram.width * ram.depth)
        ports.update(pins)
        groups[item.group].update(pins, pairs=1)
        storage.update(bits)
        if bits["fp"] or bits["fn"] or entry.status in ("missing", "unmapped"):
            issues.append({"source": key[0], "dest": key[1], "status": entry.status, **examples(item, entry.data)})
    return {"status": status, "port": ports, "storage": storage, "groups": groups, "issues": issues}


def exact(result, require_complete=False):
    return not result["issues"] and (not require_complete or not result["status"].get("partial"))


def changes(before, after):
    delta = {k: {"port": Counter(), "storage": Counter(), "control_storage": 0} for k in ("added", "removed")}
    for key, item in inventory().items():
        ram = item.ram
        for label, a, b in (("added", after[key], before[key]), ("removed", before[key], after[key])):
            out = delta[label]
            for i, want in enumerate(item.lanes):
                x, y = a.data[i], b.data[i]
                for name, bits, ground in (("port", ram.fold(x) & ~ram.fold(y), want),
                                           ("storage", x & ~y, ram.expand(want))):
                    out[name].update(tp=(bits & ground).bit_count(), fp=(bits & ~ground).bit_count())
                out["control_storage"] += (a.control[i] & ~b.control[i]).bit_count()
    return delta


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("network", type=Path, help="cdc_network.json or cdc_report.html")
    parser.add_argument("--before", type=Path, help="Earlier report for the same top and constraints")
    parser.add_argument("--strict", action="store_true", help="Require all pairs and exact current DATA")
    parser.add_argument("--require-complete", action="store_true", help="Also reject partial edges, implies --strict")
    args = parser.parse_args()
    try:
        current = load(args.network)
        result = score(current)
        if args.before:
            prior = load(args.before)
            result["before"] = score(prior)
            result["changes"] = changes(prior, current)
    except (ValueError, TypeError, LookupError, OSError) as error:
        parser.error(str(error))
    print(json.dumps(result))
    if (args.strict or args.require_complete) and not exact(result, args.require_complete):
        raise SystemExit(1)
