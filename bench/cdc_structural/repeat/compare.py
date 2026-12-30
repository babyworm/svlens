"""Compare the directed FF evidence in svlens CDC JSON and HTML exports."""

import argparse
import heapq
import itertools
import json
import mmap
import re
from array import array
from collections import Counter
from operator import itemgetter
from pathlib import Path

MARKER = b'<script id="network-data" type="application/json">'


def columns(path):
    # Ignore report-data and RTL excerpts. Decode one network column at a time.
    with path.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data:
        if path.suffix.lower() == ".json":
            raw = data[:]
        else:
            start = data.rfind(MARKER)
            end = data.find(b"</script>", start)
            if start < 0 or end < 0:
                raise ValueError(f"No CDC network in {path}")
            raw = data[start + len(MARKER) : end]
    text = raw.decode().strip()
    del raw
    token = re.compile(r'\s*"([a-z_]+)"\s*:\s*')
    decode = json.JSONDecoder().raw_decode
    index = 1
    if not text.startswith("{") or not text.endswith("}"):
        raise ValueError("Malformed network object")
    while True:
        match = token.match(text, index)
        if not match:
            raise ValueError("Malformed network field")
        value, index = decode(text, match.end())
        yield match[1], value
        del value
        while text[index].isspace():
            index += 1
        if index == len(text) - 1:
            return
        if text[index] != ",":
            raise ValueError("Missing field separator")
        index += 1


def exact(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":")).encode()


class Network:
    def __init__(self, path):
        self.limited = None
        self.steps, self.maps, self.joins = [], [], []
        self.extra = {}
        sizes = []
        bits = edges = nodes = None
        for key, rows in columns(path):
            if key == "nodes":
                self.names = [node["name"] for node in rows]
                nodes = list(map(exact, rows))
            elif key == "edges":
                edges = array("i")
                for edge in rows:
                    if len(edge) not in (3, 4, 6) or 0 in edge[3:]:
                        raise ValueError("Invalid route references")
                    edges.extend(edge + [0] * (6 - len(edge)))
            elif key == "steps":
                self.steps = list(map(exact, rows))
            elif key == "bit_maps":
                self.maps = [(exact(m), "alternate" in m) for m in rows]
                sizes = [len(m.get("more", [])) for m in rows]
            elif key == "more_paths":
                for edge, ids in rows.items():
                    if str(int(edge)) != edge:
                        raise ValueError("Invalid edge index")
                    if type(ids) is int:
                        self.extra[int(edge)] = ids
                    elif isinstance(ids, list) and all(type(ref) is int for ref in ids):
                        self.extra[int(edge)] = array("i", ids)
                    else:
                        raise ValueError("Invalid extra references")
            elif key == "joins":
                self.joins = array("i", rows)
            elif key == "edge_bits":
                if any(ref is not None and ref < 0 for ref in rows):
                    raise ValueError("Invalid bit map")
                bits = array("i", (-1 if ref is None else ref for ref in rows))
            elif key == "path_limited":
                self.limited = rows
            del rows
        if nodes is None or edges is None:
            raise ValueError("Missing FF graph")
        self.nodes, self.edges = nodes, edges
        count = len(edges) // 6
        self.bits = bits if bits is not None else array("i", [-1]) * count
        if len(self.bits) != count or len(self.joins) % 2 or 0 in self.joins:
            raise ValueError("Misaligned network tables")
        for edge, refs in self.extra.items():
            key = self.bits[edge] if 0 <= edge < count else -1
            size = sizes[key] if 0 <= key < len(sizes) else 0
            if not size or (not isinstance(refs, int) and len(refs) != size):
                raise ValueError("Extra paths do not match the edge's bit mappings")
            if isinstance(refs, int):
                self.extra[edge] = array("i", [refs]) * size
        present = sum(bool(self.edges[i]) for i in range(3, len(self.edges), 6))
        self.summary = {
            "edges": count,
            "pairs": 0,
            "with_route": present,
            "without_route": count - present,
            "path_limited": self.limited,
        }

    def path(self, ref, prefix=0):
        # Mark the first prefix's span in the primary path. The replacement
        # may itself reuse a parent join, so expand it independently.
        todo, active, result = [ref] if ref else [], set(), []
        start = stop = None
        while todo:
            step = todo.pop()
            if step is None:
                stop = len(result)
                continue
            if step == 0:
                active.remove(todo.pop())
                continue
            if step == prefix:
                start, prefix = len(result), 0
                todo.append(None)
            if step < 0:
                pos = (-step - 1) * 2
                if step in active or pos >= len(self.joins):
                    raise ValueError("Cyclic or missing join")
                active.add(step)
                todo.extend((step, 0, self.joins[pos + 1], self.joins[pos]))
            elif step <= len(self.steps):
                result.append(self.steps[step - 1])
            else:
                raise ValueError("Missing path step")
        if prefix:
            raise ValueError("Prefix absent from primary path")
        return tuple(result), start, stop

    def pairs(self, side):
        def pair(i):
            a, b = self.edges[i], self.edges[i + 1]
            if min(a, b) < 0 or max(a, b) >= len(self.nodes):
                raise ValueError("Missing FF endpoint")
            return self.names[a], self.names[b]

        for i in sorted(range(0, len(self.edges), 6), key=pair):
            yield pair(i), side, i

    def more_paths(self, i):
        refs = self.extra.get(i // 6, ())
        if not any(refs):
            return ()
        # Different ranges often follow the same steps. Cache only within this pair.
        unique = {ref: self.path(ref)[0] for ref in set(refs)}
        return tuple(unique[ref] for ref in refs)

    def evidence(self, i):
        a, b, flags, ref, prefix, replacement = self.edges[i : i + 6]
        bits = self.bits[i // 6]
        if not -1 <= bits < len(self.maps):
            raise ValueError("Invalid bit map")
        mapping, alternate = self.maps[bits] if bits >= 0 else (b"", False)
        primary, start, stop = self.path(ref, prefix)
        other = primary if alternate else ()
        if prefix:
            other = primary[:start] + self.path(replacement)[0] + primary[stop:]
        return (self.nodes[a], self.nodes[b]), flags, mapping, primary, other


def coverage(path, examples=3):
    """Check retained primary paths even if two repeated runs omit the same ones."""
    net = Network(path)
    counts = {"full": 0, "partial": 0, "missing": 0, "untraced": 0}
    lost = []
    for (src, dst), _, i in net.pairs(0):
        _, flags, _, route, _ = net.evidence(i)
        if route:
            counts["partial" if flags & 64 else "full"] += 1
            continue
        status = "untraced" if flags & 64 else "missing"
        counts[status] += 1
        if len(lost) < examples:
            lost.append({"source": src, "dest": dst, "status": status})
    return {"edges": sum(counts.values()), "routes": counts, "path_limited": net.limited, "examples": lost,
            "passed": net.limited is False and not (counts["missing"] or counts["untraced"])}


def compare(left, right, examples=3):
    a, b = graphs = Network(left), Network(right)
    result = {
        "left": a.summary,
        "right": b.summary,
        "node_inventory_changed": sorted(a.nodes) != sorted(b.nodes),
        "added": 0,
        "removed": 0,
        "changed": 0,
        "changes": Counter(),
        "examples": [],
    }
    # Sort compact edge offsets. Keep expanded paths only for this pair.
    pairs = heapq.merge(a.pairs(0), b.pairs(1))
    fields = ("endpoints", "flags", "bits", "primary", "alternate", "more_paths")
    for pair, group in itertools.groupby(pairs, itemgetter(0)):
        rows = ([], [])
        for _, side, i in group:
            rows[side].append((*graphs[side].evidence(i), graphs[side].more_paths(i)))
        before, after = map(sorted, rows)
        a.summary["pairs"] += bool(before)
        b.summary["pairs"] += bool(after)
        if before == after:
            continue
        kind = "added" if not before else "removed" if not after else "changed"
        result[kind] += 1
        reasons = [kind]
        if kind == "changed":
            if len(before) != len(after):
                reasons = ["multiplicity"]
            else:
                reasons = [
                    field
                    for k, field in enumerate(fields)
                    if any(x[k] != y[k] for x, y in zip(before, after))
                ]
            present = sum(bool(x[3]) for x in after) - sum(bool(x[3]) for x in before)
            if present:
                reasons.append("route_gained" if present > 0 else "route_lost")
            result["changes"].update(reasons)
        if len(result["examples"]) < examples:
            result["examples"].append({"source": pair[0], "dest": pair[1], "differences": reasons})
    result["same"] = a.limited == b.limited and not any(
        result[k] for k in ("added", "removed", "changed", "node_inventory_changed")
    )
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path, nargs="?")
    parser.add_argument("--check-routes", action="store_true",
                        help="Check one export for missing primary paths or exhausted path storage")
    parser.add_argument("--examples", type=int, default=3)
    args = parser.parse_args()
    if args.check_routes != (args.right is None):
        parser.error("supply one network with --check-routes or two networks for a comparison")
    try:
        report = (coverage(args.left, args.examples) if args.check_routes else
                  compare(args.left, args.right, args.examples))
    except (OSError, ValueError, TypeError, KeyError, IndexError, OverflowError) as error:
        parser.error(str(error))
    print(json.dumps(report, indent=2))
    raise SystemExit(int(not report["passed" if args.check_routes else "same"]))
