"""Score one CDC run per indexed read against three independent pin references."""

import argparse
import json
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.routes.index_reads import check_reads, sweep
from bench.cdc_structural.score.route_pairs import observe
from bench.cdc_structural.score.score import ALERT, SEVERITY, analyze

VIEWS = ("settled", *check_reads.READERS)
METRICS = ("alerts", "graph", "pins", "data", "control")


def fixtures(reference=None, split=False):
    rows = sweep.reference(reference) if reference else check_reads.examples()
    if split and reference:
        raise ValueError("The sweep verifies packed launches only")
    scalar = {}
    if split:
        for v in VIEWS:
            scalar[v] = {k: p for k, _, p in check_reads.cases(view=v, split=True)}
    for row, n, w, starts in rows:
        name = row["name"]
        refs = {v: scalar[v][name] if split else check_reads.labels(row, n, w, starts, v) for v in VIEWS}
        widths = dict.fromkeys(refs["settled"], 1) if split else {"payload": n, "addr": 2}
        yield name, check_reads.design(row, n, w, split), widths, w, refs


def review_status(net):
    # A single dynamic read can appear on both the data and selector paths.
    steps = [s for s in map(json.loads, net.steps) if s["name"] == "top.q"]
    if not any("review_arithmetic" in s.get("indexed_read", {}) for s in steps):
        return "absent"
    flags = [s.get("indexed_read", {}).get("review_arithmetic") for s in steps]
    if any(type(f) is not bool for f in flags) or len(set(flags)) != 1:
        raise ValueError("Missing or conflicting review flags at q")
    return "reviewed" if flags[0] else "unreviewed"


def routes(hit, n, w):
    pins = set()
    for lane in hit["lanes"]:
        lo, hi = lane["source"]
        a, b = lane["dest"]
        if (not all(type(v) is int for v in (lo, hi, a, b)) or not 0 <= lo < hi <= n or not 0 <= a < b <= w):
            raise ValueError("Out-of-range indexed read")
        kind = lane["kind"]
        aligned = lane.get("aligned", kind == "aligned")
        if (type(aligned) is not bool or (kind != "control" and aligned != (kind == "aligned"))
                or (kind == "broadcast" and hi - lo != 1)):
            raise ValueError("Invalid bit projection")
        left, right = range(lo, hi), range(a, b)
        links = zip(left, right, strict=True) if aligned else ((i, j) for i in left for j in right)
        pins.update((i, j, "control" if kind == "control" else "data") for i, j in links)
    roles = {role for _, _, role in pins}
    if hit["flags"] & 48 != (32 if len(roles) == 2 else 16 if "control" in roles else 0):
        raise ValueError("Role flags disagree with pin evidence")
    return pins


def add(counts, total, truth, actual, gap):
    if gap:
        counts.update(unsupported=total, unsupported_active=len(truth))
        return
    tp, fp, fn = len(truth & actual), len(actual - truth), len(truth - actual)
    counts.update(tp=tp, fp=fp, fn=fn, tn=total - tp - fp - fn)


def compare(rows, net, widths, w, refs):
    graph = observe(net)
    expected = {f"top.{s}": n for s, n in widths.items()} | {"top.q": w}
    nodes = {node["name"]: node for node in map(json.loads, net.nodes)}
    pairs = {(f"top.{s}", "top.q") for s in widths}
    if nodes.keys() - expected.keys() or graph.keys() - pairs:
        raise ValueError("Unexpected FF or graph endpoint")
    for name, node in nodes.items():
        if type(node["width"]) is not int or node["width"] != expected[name]:
            raise ValueError(f"Wrong width at {name}")
    alerts = set()
    limited = net.limited is not False
    for row in rows:
        if row["rule"].startswith("Setup_"):
            limited = True
            continue
        pair = row["source"], row["dest"]
        if pair not in pairs or row["category"] not in SEVERITY:
            raise ValueError(f"Unsupported finding {row['rule']} at {pair}")
        if row["category"] in ALERT:
            alerts.add(pair)

    scores = {v: {k: Counter() for k in METRICS} for v in VIEWS}
    gaps = {}
    for src, n in widths.items():
        pair = f"top.{src}", "top.q"
        hits = graph.get(pair, [])
        pins = set()
        if len(hits) > 1:
            raise ValueError(f"Duplicate edge {pair}")
        if not all(name in nodes for name in pair):
            gaps[src] = "missing_ff"
        elif limited or any(nodes[name].get("trace_issues") for name in pair):
            gaps[src] = "limited"
        elif hits:
            hit, = hits
            if hit["flags"] & 64 or not (hit["path"] and hit["lanes"] and hit["complete"]):
                gaps[src] = "incomplete_route"
            else:
                pins = routes(hit, n, w)
        for v, result in scores.items():
            truth = refs[v][src]
            active = {pair} if truth else set()
            gap = src in gaps
            add(result["alerts"], 1, active, {pair} & alerts, gap)
            add(result["graph"], 1, active, {pair} if hits else set(), gap)
            for key in ("pins", "data", "control"):
                want = {(i, j) for i, j, role in truth if key in ("pins", role)}
                got = {(i, j) for i, j, role in pins if key in ("pins", role)}
                add(result[key], n * w, want, got, gap)
    return scores, "incomplete" if gaps else review_status(net), gaps


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--sweep", type=Path, help="Verified CSV emitted by sweep.py")
    source.add_argument("--split", action="store_true", help="Use scalar launch FFs")
    parser.add_argument("--extended-checks", action="store_true")
    args = parser.parse_args()
    cases = list(fixtures(args.sweep, args.split))
    if len(cases) != (272 if args.sweep else 36):
        raise ValueError("Unexpected indexed-read population")
    empty = Counter(tp=0, fp=0, fn=0, tn=0, unsupported=0, unsupported_active=0)
    views = {v: {k: empty.copy() for k in METRICS} for v in VIEWS}
    review = {k: Counter(reviewed=0, unreviewed=0, absent=0, incomplete=0) for k in ("same", "different")}
    unsupported = {}
    options = ["--network-json"] + (["--extended-checks"] if args.extended_checks else [])
    for name, rtl, widths, w, refs in cases:
        rows, net = analyze(args.binary.resolve(), rtl, options, graph=True)
        result, flag, gaps = compare(rows, net, widths, w, refs)
        if gaps:
            unsupported[name] = gaps
        review["same" if refs["native"] == refs["slang"] else "different"][flag] += 1
        for v in views:
            for key in METRICS:
                views[v][key].update(result[v][key])
    print(json.dumps({
        "cases": len(cases), "split": args.split, "extended": args.extended_checks,
        "views": views, "review": review, "unsupported": unsupported,
    }, indent=2))
    if unsupported:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
