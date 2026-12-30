"""Check flash DATA and FIFO address-control projections without expanding RAM rows."""

import argparse
import json
import sys
from collections import Counter
from math import gcd
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.flash_write.labels import inventory


def rectangles(width, start, span, count, stride):
    """Yield (column mask, row mask). A stride can cross a word boundary."""
    # The starting column cycles after at most 'width' strides. Each phase
    # has a geometric row mask, even for non-contiguous subsets of rows.
    period = width // gcd(width, stride)
    step = stride * period // width
    for phase in range(min(count, period)):
        row, col = divmod(start + phase * stride, width)
        n = 1 + (count - phase - 1) // period
        rows = (1 if n == 1 else ((1 << (n * step)) - 1) // ((1 << step) - 1)) << row
        first = min(span, width - col)
        yield ((1 << first) - 1) << col, rows
        whole, tail = divmod(span - first, width)
        if whole:
            yield (1 << width) - 1, (rows * ((1 << whole) - 1)) << 1
        if tail:
            yield (1 << tail) - 1, rows << (whole + 1)


def add_lane(lane, pair, masks):
    lo, hi = lane["source"]
    a, b = lane["dest"]
    kind = lane["kind"]
    if (kind not in ("aligned", "control", "dependency", "broadcast")
            or any(type(v) is not int for v in (lo, hi, a, b))
            or not (0 <= lo < hi <= pair.size and 0 <= a < b <= pair.depth * pair.width)
            or (kind == "broadcast" and hi != lo + 1)):
        raise ValueError("Invalid flash lane")
    if "repeat" in lane:
        rep = lane["repeat"]
        count, stride = rep["count"], rep["stride"]
        if (kind == "aligned" or "aligned" in lane or type(count) is not int or count < 1
                or type(stride) is not int or stride <= 0):
            raise ValueError("Invalid flash repeat")
        span = b - a - (count - 1) * stride
        aligned = rep.get("aligned")
        if not 0 < span <= stride:
            raise ValueError("Invalid repeated column span")
    else:
        count, stride, span = 1, pair.width, b - a
        aligned = lane.get("aligned", kind == "aligned")
        if (kind == "aligned" and not aligned) or (aligned and kind in ("broadcast", "dependency")):
            raise ValueError("Invalid alignment flag")
    if type(aligned) is not bool or (aligned and span != hi - lo):
        raise ValueError("Invalid aligned column count")

    role = "address" if kind == "control" else "data"
    shared = [] if aligned else list(rectangles(pair.width, a, span, count, stride))
    for i in range(lo, hi):
        if role == "address" and pair.address(i) is None:
            continue
        rects = rectangles(pair.width, a + i - lo, 1, count, stride) if aligned else shared
        groups = masks[role].setdefault(i, {})
        for cols, rows in rects:
            groups[cols] = groups[cols] | rows if cols in groups else rows


def decode(mapping, pair):
    masks = {"data": {}, "address": {}}
    if mapping is None:
        return masks
    entries = [mapping[k] for k in ("primary", "alternate") if k in mapping] + mapping.get("more", [])
    if not entries or type(mapping["count"]) is not int or mapping["count"] != len(entries):
        raise ValueError("Incomplete flash bit map")
    for lane in entries:
        add_lane(lane, pair, masks)
    return masks


def read(graph, pairs):
    widths = {src: p.size for (src, _), p in pairs.items()}
    depths = {dst: p.depth for (_, dst), p in pairs.items()}
    widths.update({dst: p.width * p.depth for (_, dst), p in pairs.items()})
    seen, names = set(), []
    for node in graph["nodes"]:
        name = node["name"]
        names.append(name)
        if name in widths:
            if (name in seen or node["width"] != widths[name]
                    or (name in depths and node["storage_depth"] != depths[name])):
                raise ValueError(f"Ambiguous or wrong-width flash node {name}")
            seen.add(name)
    actual = {}
    for edge, ref in zip(graph["edges"], graph["edge_bits"], strict=True):
        a, b, flags = edge[:3]
        if any(type(i) is not int or not 0 <= i < len(names) for i in (a, b)):
            raise ValueError("Invalid FF index")
        key = names[a], names[b]
        if key not in pairs:
            continue
        if key in actual or type(flags) is not int:
            raise ValueError(f"Duplicate or malformed edge {key}")
        if ref is None:
            actual[key] = ("unmapped", None)
        elif type(ref) is not int or not 0 <= ref < len(graph["bit_maps"]):
            raise ValueError("Invalid flash bit map reference")
        else:
            actual[key] = ("partial" if flags & 64 else "full", graph["bit_maps"][ref])
    return actual


def tally(pair, role, groups, out):
    """Merge overlaps by column before counting individual projected bits."""
    examples = {}
    all_rows = (1 << pair.depth) - 1
    for i in range(pair.size):
        expected = pair.data(i) if role == "data" else pair.address(i)
        if expected is None:
            continue
        covered = [0] * pair.width
        for cols, rows in groups.get(i, {}).items():
            while cols:
                j = (cols & -cols).bit_length() - 1
                covered[j] = covered[j] | rows if covered[j] else rows
                cols &= cols - 1
        for j, rows in enumerate(covered):
            want = bool(expected & (1 << j))
            hits = rows.bit_count()
            present, absent = ("tp", "fn") if want else ("fp", "tn")
            out["port"][present if hits else absent] += 1
            out["storage"][present] += hits
            out["storage"][absent] += pair.depth - hits
            if hits != (pair.depth if want else 0):
                field = role + ("_missing" if want else "_extra")
                if field not in examples:
                    diff = all_rows ^ rows if want else rows
                    examples[field] = {"source_offset": i, "write_lane": j, "row": (diff & -diff).bit_length() - 1}
    return examples


def score(graph):
    pairs = inventory()
    actual = read(graph, pairs)
    status, issues = Counter(), []
    stats = {role: {view: Counter(tp=0, fp=0, fn=0, tn=0) for view in ("port", "storage")}
             for role in ("data", "address")}
    for key, pair in pairs.items():
        state, mapping = actual.get(key, ("missing", None))
        status[state] += 1
        if mapping is None and state in ("full", "partial"):
            raise ValueError("Missing referenced bit map")
        masks = decode(mapping, pair)
        examples = {}
        for role, counts in stats.items():
            examples.update(tally(pair, role, masks[role], counts))
        if examples or state in ("missing", "unmapped"):
            issues.append({"source": key[0], "dest": key[1], "status": state, **examples})
    return {"status": status, **stats, "issues": issues}


def load(path):
    return score({k: v for k, v in columns(path) if k in ("nodes", "edges", "edge_bits", "bit_maps")})


def exact(result, require_complete=False):
    return not result["issues"] and (not require_complete or not result["status"].get("partial"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("network", type=Path, help="cdc_network.json or cdc_report.html")
    parser.add_argument("--before", type=Path, help="Optional earlier report for the same design")
    parser.add_argument("--strict", action="store_true", help="Require exact DATA and address coverage")
    parser.add_argument("--require-complete", action="store_true", help="Also require full edges, implies --strict")
    args = parser.parse_args()
    try:
        result = load(args.network)
        if args.before:
            result["before"] = load(args.before)
    except (LookupError, TypeError, OSError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(result))
    if (args.strict or args.require_complete) and not exact(result, args.require_complete):
        raise SystemExit(1)
