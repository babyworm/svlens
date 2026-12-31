"""Score request-to-grant dependencies at the six probe boundaries."""

import argparse
import json
from pathlib import Path


def labels():
    matrix = json.loads(Path(__file__).with_name("labels.json").read_text())["warmup_valid"]
    if len(matrix) != 6 or any(len(row) != 6 for row in matrix):
        raise ValueError("Expected a 6 by 6 label matrix")
    expected = {(i, j): warm for i, row in enumerate(matrix) for j, warm in enumerate(row)}
    witnesses = [v for v in expected.values() if v is not None]
    if len(witnesses) != 18 or any(not isinstance(v, int) or not 0 <= v < 64 for v in witnesses):
        raise ValueError("Expected 18 six-bit warm-up vectors")
    return expected


def bit_evidence(row):
    """Return True for the exact lane, False for coarse evidence, None for a conflict."""
    if "selector_bits" in row:
        if "source_bits" in row or "dest_bits" in row:
            raise ValueError("Control and positional ranges share a row")
        spans = [(entry.get("source_bit"), span["low"], span["high"])
                 for entry in row["selector_bits"] for span in entry["dest_bits"]]
        if not any(bit in (None, 106) and lo == 0 and 0 <= hi < 66 for bit, lo, hi in spans):
            return None
        return (106, 0, 0) in spans

    exact = True
    for key, bit, width in (("source_bits", 106, 107), ("dest_bits", 0, 66)):
        if key not in row:
            exact = False
            continue
        lo, hi = row[key]["low"], row[key]["high"]
        if not 0 <= lo <= bit <= hi < width:
            return None
        exact &= lo == hi
    return exact


def score(rows):
    slots = {i: f"probe.bus[{i // 3}].port[{i % 3}].src" for i in range(6)}
    sources = {s + ".tl_d_o[106:0]": i for i, s in slots.items()}
    dests = {s + ".tl_d_i[65:0]": i for i, s in slots.items()}
    gold = {pair for pair, warm in labels().items() if warm is not None}
    hits, specific, conflicts, copies = set(), set(), set(), set()
    for row in rows:
        if row["source"] not in sources or row["dest"] not in dests:
            continue
        pair = sources[row["source"]], dests[row["dest"]]
        if row["kind"] == "direct":
            copies.add(pair)
        elif row["kind"] != "approximate":
            raise ValueError(f"Unexpected kind for {pair}")
        # A coarse port dependency is useful. Explicit ranges that exclude
        # a_valid or a_ready cannot explain this observation.
        exact = bit_evidence(row)
        if exact is None:
            conflicts.add(pair)
            continue
        hits.add(pair)
        if exact and row["kind"] == "approximate":
            specific.add(pair)

    def indices(pairs):
        return [list(pair) for pair in sorted(pairs)]

    return {
        "pairs": 36,
        "tp": len(gold & hits),
        "fn": len(gold - hits),
        "fp": len(hits - gold),
        "tn": 36 - len(hits | gold),
        "missing": indices(gold - hits),
        "extra": indices(hits - gold),
        "bit_specific_tp": len(gold & specific),
        "direct_claims": indices(copies),
        "conflicting_bits": indices(conflicts),
    }


def grade(report):
    rows = report["connections"]
    if report["top"] != "probe" or len(rows) != report["summary"]["connections_analyzed"]:
        raise ValueError("Wrong top or incomplete report")
    return score(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()
    result = grade(json.loads(args.report.read_text()))
    print(json.dumps(result))
    if args.strict and any(result[key] for key in ("fn", "fp", "direct_claims", "conflicting_bits")):
        raise SystemExit(1)
