"""Port-pair and bit correspondence scoring for indexed data paths."""

import csv
import json
import re
from collections import Counter, defaultdict
from itertools import product
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "conn_arrays"
PREFIX = ROOT.parent / "conn_reduction/prefix"
WIDTH = re.compile(r"\[\d+:\d+\]$")


def designs():
    yield "array", ROOT / "arrays.sv", "top", []
    yield "direction", ROOT / "directions/directions.sv", "array_directions", []
    for mode, name, _, _ in loops():
        yield name, ROOT / "loops/loops.sv", "top", [f"-GMODE={mode}"]
    for row in prefixes():
        yield "prefix_" + row["name"], PREFIX / "prefix.sv", "top", ["-GMODE=" + row["mode"]]


def prefixes():
    with (PREFIX / "labels.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if [int(r["mode"]) for r in rows] != list(range(8)) or len({r["name"] for r in rows}) != 8:
        raise ValueError("Expected eight recurrence modes")
    return rows


def loops():
    with (ROOT / "loops/labels.csv").open(newline="") as stream:
        rows = list(csv.reader(stream))[1:]
    if [int(row[0]) for row in rows] != list(range(9)):
        raise ValueError("Expected nine fixed loop modes")
    return rows


def fixtures():
    for family, path in (("array", ROOT), ("direction", ROOT / "directions")):
        doc = json.loads((path / "labels.json").read_text())
        top = doc["top"] + "."
        inputs = doc["inputs"]
        sources = {src for row in inputs.values() for src in row["sources"]}
        pairs = {(top + src, top + dest): {} for src, dest in product(sources, inputs)}
        for pin, row in inputs.items():
            for src, (lo, hi) in row["sources"].items():
                pairs[top + src, top + pin] = {(i - lo, i): "direct" for i in range(lo, hi + 1)}
        gaps = {top + pin: row["gaps"] for pin, row in inputs.items()}
        drivers = {top + net: row["overlap"] for net, row in doc.get("drivers", {}).items()}
        yield family, family, pairs, gaps, drivers

    for _, name, low, high in loops():
        pairs = {(src, "top.r.d"): {} for src in ("top.ta.q", "top.tb.q", "top.s.q")}
        holes = []
        for word, label in enumerate((low, high)):
            for offset in range(4):
                bit = word * 4 + offset
                if label == "x":
                    holes.append(bit)
                    continue
                kind = "direct"
                if "|" in label:
                    kind = "approximate"
                    pairs["top.s.q", "top.r.d"][0, bit] = kind
                for side, pos in label.split("|"):
                    pairs[f"top.t{side}.q", "top.r.d"][4 * int(pos) + offset, bit] = kind
        gaps = {"top.r.d": [holes[0], holes[-1]] if holes else None}
        yield "loop", name, pairs, gaps, {}

    for row in prefixes():
        pairs = {(f"top.s{i}.q", f"top.r{j}.d"): {(0, 0): "approximate"} if str(i) in row[f"bit{j}"] else {}
                 for i, j in product(range(4), repeat=2)}
        yield "prefix", "prefix_" + row["name"], pairs, {}, {}


def collect(reports):
    cases, predictions = defaultdict(dict), defaultdict(lambda: defaultdict(list))
    for family, name, pairs, gaps, drivers in fixtures():
        prefix = name + "/" if family in {"loop", "prefix"} else ""
        report = reports.get(name, {})
        for suffix, rule, subjects in (
            ("gaps", "UNDRIVEN_INPUT", gaps),
            ("drivers", "MULTIPLE_DRIVERS", drivers),
        ):
            if not subjects:
                continue
            key = family + "_" + suffix
            cases[key].update({prefix + port: span for port, span in subjects.items()})
            for row in report.get("issues", []):
                if row["type"] == rule:
                    predictions[key][prefix + row["port"]].append((row, report))

        index = {}
        for (src, dst), bits in pairs.items():
            key = family + ("_selectors" if src == "top.s.q" else "_pairs")
            path = f"{prefix}{src} -> {dst}"
            cases[key][path] = bits or None
            index[src, dst] = key, path
        for row in report.get("connections", []):
            pair = tuple(WIDTH.sub("", row[field]) for field in ("source", "dest"))
            if pair in index:
                key, path = index[pair]
                predictions[key][path].append(row)
    for key, subjects in cases.items():
        yield key, subjects, predictions[key]


def positions(span, width):
    low, high = span["low"], span["high"]
    if not 0 <= low <= high < width:
        raise ValueError("Invalid bit range")
    return range(low, high + 1)


def lanes(row, selector):
    if selector:
        if "source_bits" in row or "dest_bits" in row:
            raise ValueError("Selector edges do not use positional copy ranges")
        if "selector_bits" not in row:
            return None
        bits = []
        for group in row["selector_bits"]:
            # top.s.q is scalar. An omitted source index is unambiguous here.
            if group.get("source_bit", 0) != 0 or not group["dest_bits"]:
                raise ValueError("Invalid scalar selector")
            for span in group["dest_bits"]:
                bits.extend((0, dst) for dst in positions(span, 8))
        if not bits:
            raise ValueError("Empty selector range")
        return bits
    if "selector_bits" in row:
        raise ValueError("Unexpected selector on data edge")
    if "source_bits" not in row and "dest_bits" not in row:
        return None
    return list(zip(positions(row["source_bits"], 8), positions(row["dest_bits"], 16), strict=True))


def bit_evidence(cases, predictions, selector):
    gold = {(key, pair): kind for key, mapping in cases.items() for pair, kind in (mapping or {}).items()}
    seen = Counter()
    invalid, unavailable, wrong_kind = set(), set(), set()
    for key, rows in predictions.items():
        for row in rows:
            try:
                pairs = lanes(row, selector)
            except (ValueError, TypeError, AttributeError, KeyError):
                invalid.add(key)
                continue
            if pairs is None:
                unavailable.add(key)
                continue
            for pair in pairs:
                seen[key, pair] += 1
                if (key, pair) in gold and row.get("kind") != gold[key, pair]:
                    wrong_kind.add((key, pair))

    def names(bits):
        return [f"{key} ({i}->{j})" for key, (i, j) in sorted(bits)]

    missing = gold.keys() - seen.keys()
    extra = seen.keys() - gold.keys()
    repeated = {k for k, count in seen.items() if count > 1}
    duplicates = {key for key, _ in repeated} | {key for key in unavailable if len(predictions[key]) > 1}
    hits = {key for key in predictions if cases[key]}
    if selector:
        # Selector destinations are optional metadata in older reports.
        bad = {key for key in hits if any(row.get("kind") != "approximate" for row in predictions[key])}
    else:
        bad = invalid | unavailable | {key for key, _ in missing | extra | wrong_kind}
    matched = len(gold) - len(missing)
    details = {
        "expected": len(gold),
        "reported": len(seen),
        "matched": matched,
        "precision": matched / len(seen) if seen else None,
        "missing": names(missing),
        "extra": names(extra),
        "duplicates": names(repeated),
        "wrong_kind": names(wrong_kind),
        "invalid": sorted(invalid),
        "unavailable": sorted(unavailable),
    }
    return sorted((bad | duplicates) & hits), sorted(duplicates), details
