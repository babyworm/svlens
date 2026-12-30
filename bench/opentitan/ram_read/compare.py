"""Score Earlgrey RAM-to-capture DATA columns and their repeated storage rows."""

import argparse
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.flash_write.compare import decode, exact, tally
from bench.opentitan.ram_read.labels import inventory


def transpose(lane):
    """Model capture offsets as sources and the RAM as a repeated destination."""
    if "repeat" in lane:
        raise ValueError("Unexpected destination repeat on direct RAM read")
    result = dict(lane, source=lane["dest"], dest=lane["source"])
    if "source_repeat" in result:
        result["repeat"] = result.pop("source_repeat")
    if result["kind"] == "broadcast":
        lo, hi = lane["source"]
        if hi - lo != 1:
            raise ValueError("Invalid read broadcast")
        result["kind"] = "dependency"
    return result


def coverage(mapping, port):
    if mapping is None:
        return {}
    entries = [mapping[k] for k in ("primary", "alternate") if k in mapping] + mapping.get("more", [])
    transposed = {"count": mapping["count"], "more": [transpose(lane) for lane in entries]}
    return decode(transposed, port)["data"]


def read(graph, pairs):
    sources = {s: p for (s, _), p in pairs.items()}
    widths = {s: p.width * p.depth for s, p in sources.items()}
    widths.update({d: p.width for (_, d), p in pairs.items()})
    seen, names = set(), []
    for node in graph["nodes"]:
        name = node["name"]
        names.append(name)
        if name not in widths:
            continue
        if name in seen or node["width"] != widths[name]:
            raise ValueError(f"Duplicate or wrong-width RAM read endpoint {name}")
        if name in sources:
            # The two per-writer nodes carry array dimensions without storage_depth.
            depth = sources[name].depth
            if (node.get("storage_depth", depth) != depth
                    or node.get("dimensions", [[0, depth - 1]]) != [[0, depth - 1]]):
                raise ValueError(f"Invalid memory geometry for {name}")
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
            raise ValueError(f"Duplicate or malformed RAM read {key}")
        if ref is None:
            actual[key] = ("unmapped", None)
        elif (type(ref) is not int or not 0 <= ref < len(graph["bit_maps"])
              or graph["bit_maps"][ref] is None):
            raise ValueError("Invalid read bit map reference")
        else:
            actual[key] = ("partial" if flags & 64 else "full", graph["bit_maps"][ref])
    return actual


def counts():
    return {scope: Counter(tp=0, fp=0, fn=0, tn=0) for scope in ("port", "storage")}


def score(graph):
    pairs = inventory()
    actual = read(graph, pairs)
    status, issues = Counter(), []
    writers, physical = counts(), counts()
    merged = defaultdict(dict)
    for key, port in pairs.items():
        state, mapping = actual.get(key, ("missing", None))
        status[state] += 1
        masks = coverage(mapping, port)
        examples = tally(port, "data", masks, writers)
        if examples or state in ("missing", "unmapped"):
            issue = {"source": key[0], "dest": key[1], "status": state}
            for kind, sample in examples.items():
                issue[kind.removeprefix("data_")] = {
                    "column": sample["write_lane"], "row": sample["row"], "capture_offset": sample["source_offset"]
                }
            issues.append(issue)
        # Keep a second denominator for distinct physical read ports. A
        # missing writer must still fail the per-writer comparison above.
        combined = merged[port]
        for offset, groups in masks.items():
            dest = combined.setdefault(offset, {})
            for cols, rows in groups.items():
                dest[cols] = dest.get(cols, 0) | rows
    for port, masks in merged.items():
        tally(port, "data", masks, physical)
    return {"status": status, **writers, "physical": {"ports": len(merged), **physical}, "issues": issues}


def load(path):
    return score({k: v for k, v in columns(path) if k in ("nodes", "edges", "edge_bits", "bit_maps")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("network", type=Path, help="cdc_network.json or cdc_report.html")
    parser.add_argument("--before", type=Path, help="Earlier report for the same design and constraints")
    parser.add_argument("--strict", action="store_true", help="Require exact DATA for every writer/read pair")
    parser.add_argument("--require-complete", action="store_true", help="Reject partial edges too, implies --strict")
    args = parser.parse_args()
    try:
        result = load(args.network)
        if args.before:
            result["before"] = load(args.before)
    except (LookupError, TypeError, ValueError, OSError) as error:
        parser.error(str(error))
    print(json.dumps(result))
    if (args.strict or args.require_complete) and not exact(result, args.require_complete):
        raise SystemExit(1)
