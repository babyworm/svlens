"""Compare svlens mask Q to FIFO storage D pins in the pinned Earlgrey socket cut."""

import argparse
import json
import re
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .arbiter_net import HERE, executable, stage_cut
    from .check_control import labels
else:
    from arbiter_net import HERE, executable, stage_cut
    from check_control import labels


CONTROL = re.compile(r" \[(\d+)(?::(\d+))?\] -> \[(\d+)(?::(\d+))?\] control")


def records(mapping):
    return [mapping["primary"], *([mapping["alternate"]] if "alternate" in mapping else []),
            *mapping.get("more", ())]


def graph_pins(mapping):
    lanes = records(mapping)
    if type(mapping["count"]) is not int or len(lanes) != mapping["count"]:
        raise ValueError("Incomplete graph bit mapping")
    result = set()
    for lane in lanes:
        lo, hi = lane["source"]
        start, end = lane["dest"]
        aligned = lane.get("aligned", False)
        if (lane["kind"] != "control" or not isinstance(aligned, bool)
                or not all(type(n) is int for n in (lo, hi, start, end))
                or not (0 <= lo < hi <= 2 and 0 <= start < end <= 212)):
            raise ValueError("Invalid mask-to-storage mapping")
        if aligned:
            result.update(zip(range(lo, hi), range(start, end), strict=True))
        else:
            result.update((i, j) for i in range(lo, hi) for j in range(start, end))
    return result


def intervals(row, mapping):
    # This RDC has one reset covering the whole source, and no reset on the
    # destination. Each internal control route contributes exactly one range.
    text, _, tail = row["rationale"].partition(" path with asynchronous resets ")
    if row["source_domain"] != row["dest_domain"] or not tail.startswith("branch.rst_main_ni (active low) -> none."):
        raise ValueError("Unexpected clock or reset boundary")
    matches = list(CONTROL.finditer(text))
    if not matches or len(matches) != mapping["count"] or "Same-clock" + "".join(m[0] for m in matches) != text:
        raise ValueError("Missing or ambiguous RDC control ranges")
    routes = set()
    for match in matches:
        a, b, c, d = match.groups()
        # Rationale ranges are inclusive. HTML uses half-open packed offsets.
        lo, hi, start, end = int(b or a), int(a) + 1, int(d or c), int(c) + 1
        if not (0 <= lo < hi <= 2 and 0 <= start < end <= 212):
            raise ValueError("Control range exceeds the declared FF width")
        routes.add((lo, hi, start, end))
    for example in records(mapping):
        if example["kind"] != "control" or (*example["source"], *example["dest"]) not in routes:
            raise ValueError("HTML example disagrees with the RDC ranges")
    if "more" in mapping:
        if {(*item["source"], *item["dest"]) for item in records(mapping)} != routes:
            raise ValueError("HTML graph disagrees with the RDC ranges")
        return graph_pins(mapping)
    # Equal multi-bit widths admit both aligned and all-to-all readings.
    # Accept them only when every possible pin is already present without them.
    definite = set()
    ambiguous = set()
    for lo, hi, start, end in routes:
        pins = ambiguous if hi - lo == end - start > 1 else definite
        pins.update((i, j) for i in range(lo, hi) for j in range(start, end))
    if ambiguous - definite:
        raise ValueError("Control text cannot distinguish aligned and all-to-all lanes")
    return definite


def score(report, network) -> dict:
    """Score (socket, Q bit, D bit) pairs. Pass None for a network-only check."""
    pins = {(r.socket, r.source_bit, r.target_bit): r.label
            for r in labels() if r.source == "mask_q" and r.target == "storage_d"}
    expected = {key for key, label in pins.items() if label == "live"}
    pairs = {}
    for socket in {key[0] for key in pins}:
        base = f"branch.u_sm1_{socket}."
        pairs[base + "gen_arb_ppc.u_reqarb.gen_normal_case.mask",
              base + "u_devicefifo.reqfifo.gen_normal_fifo.gen_depth_gt1.storage"] = socket
    if len(pairs) != 13 or len(pins) != 5512 or network["path_limited"] is not False:
        raise ValueError("Incomplete socket inventory or limited graph")

    maps = {}
    nodes = network["nodes"]
    for (a, b, flags, *_), ref in zip(network["edges"], network["edge_bits"], strict=True):
        if not (0 <= a < len(nodes) and 0 <= b < len(nodes)):
            raise ValueError("Invalid FF index")
        src, dst = nodes[a], nodes[b]
        key = src["name"], dst["name"]
        if key not in pairs:
            continue
        if ((src["width"], dst["width"]) != (2, 212) or not src.get("reset_async")
                or src.get("reset_polarity") != "active_low" or dst.get("reset")):
            raise ValueError(f"Unexpected FF widths or resets for {key}")
        # Flag 16 marks control-only routes, 32 mixed roles and 64 partial evidence.
        if key in maps or flags & (16 | 32 | 64) != 16 or ref is None or not 0 <= ref < len(network["bit_maps"]):
            raise ValueError(f"Missing, partial, mixed or duplicate control edge for {key}")
        maps[key] = network["bit_maps"][ref]

    actual = set()
    if maps.keys() != pairs.keys():
        raise ValueError(f"Missing graph evidence for {pairs.keys() - maps.keys()}")
    if report is None:
        for key, mapping in maps.items():
            actual.update((pairs[key], i, j) for i, j in graph_pins(mapping))
    else:
        seen = set()
        for row in report["crossings"]:
            key = row["source"], row["dest"]
            if row["rule"] != "Rdc_crossing" or key not in pairs:
                continue
            if key in seen:
                raise ValueError(f"Duplicate RDC row for {key}")
            seen.add(key)
            actual.update((pairs[key], i, j) for i, j in intervals(row, maps[key]))
        if seen != pairs.keys():
            raise ValueError(f"Missing RDC evidence for {pairs.keys() - seen}")
    return {"sockets": len(pairs), "pins": len(pins), "tp": len(actual & expected), "tn": len(pins.keys() - expected - actual),
                "fp": len(actual - expected), "fn": len(expected - actual),
                "extra": sorted(actual - expected), "missing": sorted(expected - actual)}


def compare(checkout, svlens="svlens", *, graph_only=False, network_json=False):
    """Run a release binary against the same hashed RTL cut used by the independent checker."""
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        sources = stage_cut(Path(checkout), tmp)
        cmd = [executable(str(svlens)), "cdc", "--single-unit", "--top", "branch", *sources, "-q", "-o", "."]
        if not graph_only:
            cmd.append("--extended-checks")
        if network_json:
            cmd += ["--network-json", "--format", "json"]
        else:
            cmd += ["--format", "html" if graph_only else "all"]
        subprocess.run(cmd, cwd=tmp, check=True, timeout=120, stdout=subprocess.DEVNULL)
        if network_json:
            network = json.loads((tmp / "cdc_network.json").read_text())
        else:
            html = (tmp / "cdc_report.html").read_text()
            tag = '<script id="network-data" type="application/json">'
            if html.count(tag) != 1:
                raise ValueError("Expected one embedded FF network")
            network = json.loads(html.split(tag, 1)[1].split("</script>", 1)[0])
        return score(None if graph_only else json.loads((tmp / "cdc_report.json").read_text()), network)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, default=HERE.parent / ".ot-src")
    parser.add_argument("--svlens", default="svlens")
    parser.add_argument("--graph-only", action="store_true", help="Use the ordinary CDC graph without RDC text")
    parser.add_argument("--network-json", action="store_true", help="Read the standalone CDC graph")
    parser.add_argument("--strict", action="store_true", help="Fail if a pin is missing or extra")
    args = parser.parse_args()
    try:
        result = compare(args.checkout, args.svlens, graph_only=args.graph_only, network_json=args.network_json)
    except (OSError, ValueError, LookupError, TypeError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    print(json.dumps(result))
    if args.strict and (result["fp"] or result["fn"]):
        raise SystemExit(1)
