"""Measure structural control pins from an Earlgrey network against independent Q/D labels."""

import argparse
import json
import sys
from collections import Counter
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.i2c_index import check_index
from bench.opentitan.word_index import check_words


def labels():
    widths = {}
    irq = {}
    for src, dst, expected in check_index.top_pairs():
        widths[src] = check_index.SOURCES[src.rsplit(".", 1)[1]]
        widths[dst] = 47 if dst.endswith(".mio_oe_retreg_q") else 1
        irq[src, dst] = expected
    yield "i2c_index", widths, irq

    widths = {}
    for _, src, dst, width, _ in check_words.inventory():
        widths["top_earlgrey." + src] = width
        widths["top_earlgrey." + dst] = 64
    yield "word_index", widths, {(src, dst): pins for src, dst, pins in check_words.top_pairs()}


def measure(net, widths, truth):
    """Every labeled bit pair remains in the denominator, even without a matching edge."""
    nodes = net["nodes"]
    names = [r["name"] for r in nodes]
    targets = {dst for _, dst in truth}
    observed = {}
    for node in nodes:
        name = node["name"]
        if name not in widths:
            continue
        if name in observed or type(node["width"]) is not int or node["width"] != widths[name]:
            raise ValueError(f"Unexpected width or duplicate register {name}")
        if name in targets and node.get("trace_issues"):
            raise ValueError(f"Incomplete capture trace at {name}")
        observed[name] = node["width"]
    if observed != widths:
        raise ValueError(f"Missing registers: {sorted(widths.keys() - observed.keys())}")

    actual = {key: set() for key in truth}
    for (a, b, flags, *_), ref in zip(net["edges"], net["edge_bits"], strict=True):
        if not all(type(i) is int and 0 <= i < len(nodes) for i in (a, b)):
            raise ValueError("Unknown register index")
        src, dst = names[a], names[b]
        if (src, dst) not in truth:
            continue
        if actual[src, dst]:
            raise ValueError(f"Duplicate edge {src} -> {dst}")
        if (type(flags) is not int or flags & (16 | 32 | 64) != 16
                or type(ref) is not int or not 0 <= ref < len(net["bit_maps"])):
            raise ValueError(f"Missing or partial control mapping {src} -> {dst}")
        mapping = net["bit_maps"][ref]
        entries = [mapping[k] for k in ("primary", "alternate") if k in mapping] + mapping.get("more", [])
        if not entries or type(mapping["count"]) is not int or len(entries) != mapping["count"]:
            raise ValueError("Incomplete bit mapping")
        for lane in entries:
            lo, hi = lane["source"]
            start, end = lane["dest"]
            aligned = lane.get("aligned", False)
            if (lane["kind"] != "control" or type(aligned) is not bool
                    or not all(type(x) is int for x in (lo, hi, start, end))
                    or not (0 <= lo < hi <= widths[src] and 0 <= start < end <= widths[dst])):
                raise ValueError(f"Invalid control range {src} -> {dst}")
            left, right = range(lo, hi), range(start, end)
            actual[src, dst].update(zip(left, right, strict=True) if aligned else
                                    ((i, j) for i in left for j in right))

    counts, differences = Counter(), []
    for (src, dst), pins in truth.items():
        seen = actual[src, dst]
        total = widths[src] * widths[dst]
        counts.update(tp=len(pins & seen), fn=len(pins - seen), fp=len(seen - pins), tn=total - len(pins | seen))
        if pins != seen:
            differences.append({"source": src, "dest": dst,
                                "missing": sorted(pins - seen), "extra": sorted(seen - pins)})
    return {"counts": dict(counts), "differences": differences}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("network", type=Path, help="cdc_network.json or cdc_report.html")
    parser.add_argument("--strict", action="store_true", help="Fail on a missing or extra pin")
    args = parser.parse_args()
    try:
        graph = {key: value for key, value in columns(args.network)
                 if key in ("nodes", "edges", "edge_bits", "bit_maps")}
        result = {name: measure(graph, sizes, pins) for name, sizes, pins in labels()}
    except (ValueError, OSError, LookupError, TypeError) as error:
        parser.error(str(error))
    print(json.dumps(result))
    if args.strict and any(row["differences"] for row in result.values()):
        raise SystemExit(1)
