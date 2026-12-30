"""Compare all Earlgrey dual-port RAM writer candidates to fixed FF labels."""

import argparse
import json
import sys
from collections import Counter
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.cdc_structural.repeat.compare import columns
from bench.opentitan.dual_write.labels import inventory
from bench.opentitan.flash_write.compare import read
from bench.opentitan.masked_ram.compare import counts, decode
from bench.opentitan.masked_ram.labels import Ram


def extract(graph):
    pairs = inventory()
    targets = {dst: item for (_, dst), item in pairs.items()}
    # Older exports carry dimensions but omit storage_depth on multi-writer nodes.
    nodes = list(graph["nodes"])
    for i, node in enumerate(nodes):
        pair = targets.get(node["name"])
        if pair is None:
            continue
        dims = [[0, pair.depth - 1]]
        if (node.get("dimensions", dims) != dims or node.get("element_packed", [pair.width - 1, 0])
                != [pair.width - 1, 0] or not ("dimensions" in node or "storage_depth" in node)):
            raise ValueError(f"Unexpected RAM dimensions at {node['name']}")
        if "storage_depth" not in node:
            nodes[i] = dict(node, storage_depth=pair.depth)
    actual = read(dict(graph, nodes=nodes), pairs)
    names = [n["name"] for n in graph["nodes"]]
    outside = []
    for a, b, *_ in graph["edges"]:
        key = names[a], names[b]
        if key[1] in targets and key not in pairs:
            outside.append({"source": key[0], "dest": key[1]})
    return actual, outside


def lanes(entry, pair):
    if entry[1] is None:
        return [0] * pair.size, [0] * pair.size
    return decode(entry[1], pair.size, pair.width * pair.depth)


def assess(actual, outside):
    classes = Counter(tp=0, tn=0, fp=0, fn=0)
    status, controls = Counter(), Counter()
    data = {"port": Counter(), "storage": Counter()}
    issues = []
    for key, pair in inventory().items():
        state, mapping = actual.get(key, ("missing", None))
        status[state] += 1
        hit = state != "missing"
        label = ("tp" if hit else "fn") if pair.active else ("fp" if hit else "tn")
        classes[label] += 1
        observed, control = lanes((state, mapping), pair)
        ram = Ram("", pair.width, pair.depth, pair.width)
        expected = [p.data for p in pair.pins]
        data["port"].update(counts(map(ram.fold, observed), expected, pair.width))
        projected = [ram.expand(mask) for mask in expected]
        bits = counts(observed, projected, pair.width * pair.depth)
        data["storage"].update(bits)
        # A graph control lane combines EN, ADDR and mux select. Report
        # source offsets once, without guessing which ADDR pin it reaches.
        ctrl = counts((int(bool(c)) for c in control), (int(p.control) for p in pair.pins), 1)
        controls.update(ctrl)
        if label in ("fp", "fn") or bits["fp"] or bits["fn"] or ctrl["fp"] or ctrl["fn"] or state == "unmapped":
            issue = {"source": key[0], "dest": key[1], "status": state, "pair": label}
            if bits["fp"] or bits["fn"]:
                index = next(i for i, want in enumerate(projected) if observed[i] != want)
                diff = observed[index] ^ projected[index]
                offset = (diff & -diff).bit_length() - 1
                row, col = divmod(offset, pair.width)
                issue["data"] = {"fp": bits["fp"], "fn": bits["fn"], "offset": index, "row": row,
                                 "column": col, "expected": bool(projected[index] & (1 << offset))}
            for role, extra in (("extra_control", True), ("missing_control", False)):
                indexes = [i for i, p in enumerate(pair.pins)
                           if bool(control[i]) == extra and p.control != extra]
                if indexes:
                    issue[role] = indexes
            issues.append(issue)
    return {"pairs": classes, "status": status, "data": data, "control_offsets": controls,
            "outside_inventory": outside, "issues": issues}


def score(graph):
    return assess(*extract(graph))


def exact(result, require_complete=False, strict_control=False):
    return not (result["outside_inventory"] or result["pairs"]["fp"] or result["pairs"]["fn"]
                or result["status"].get("unmapped") or result["data"]["storage"]["fp"]
                or result["data"]["storage"]["fn"] or result["control_offsets"]["fn"]
                or (strict_control and result["control_offsets"]["fp"])
                or (require_complete and result["status"].get("partial")))


def changes(before, after):
    result = Counter()
    for key, pair in inventory().items():
        first, last = (side.get(key, ("missing", None)) for side in (before, after))
        if first == last:
            continue
        result["changed_pairs"] += 1
        for role, old, new in zip(("data", "control"), lanes(first, pair), lanes(last, pair), strict=True):
            result[role + "_added"] += sum((b & ~a).bit_count() for a, b in zip(old, new, strict=True))
            result[role + "_removed"] += sum((a & ~b).bit_count() for a, b in zip(old, new, strict=True))
    return result


def read_network(path):
    return extract({k: v for k, v in columns(path) if k in ("nodes", "edges", "edge_bits", "bit_maps")})


def load(path, before=None):
    actual, outside = read_network(path)
    result = assess(actual, outside)
    if before:
        old, extra = read_network(before)
        result["before"] = assess(old, extra)
        result["change"] = changes(old, actual)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("network", type=Path)
    parser.add_argument("--before", type=Path, help="Earlier graph with the same design and settings")
    parser.add_argument("--strict", action="store_true", help="Require exact FF pairs, DATA and control recall")
    parser.add_argument("--strict-control", action="store_true", help="Also reject extra control offsets")
    parser.add_argument("--require-complete", action="store_true", help="Also reject partial mappings")
    args = parser.parse_args()
    try:
        summary = load(args.network, args.before)
    except (LookupError, TypeError, ValueError, OSError) as error:
        parser.error(str(error))
    print(json.dumps(summary))
    if args.strict or args.strict_control or args.require_complete:
        sys.exit(not exact(summary, args.require_complete, args.strict_control))
