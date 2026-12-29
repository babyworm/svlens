"""Score fixed connectivity labels. An empty report still has the full denominator."""

import argparse
import json
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

if __package__:
    from . import array_cases
else:
    import array_cases

BENCH = Path(__file__).resolve().parents[1]
# Fixture, top (or all labeled tops), rule, scoring unit.
SETS = {
    "width": ("packed.sv", "packed_casts", "WIDTH_MISMATCH", "consumer"),
    "multidriver": ("packed.sv", "top", "MULTIPLE_DRIVERS", "wire"),
    "undriven": ("masked.sv", "masked_inputs", "UNDRIVEN_INPUT", "input"),
    "reduction": ("parity.sv", "parity_pins", None, "bit-to-pin"),
    "open": ("pins.sv", None, "DANGLING_OUTPUT", "output"),
}


def labels(name):
    return json.loads((BENCH / f"conn_{name}" / "labels.json").read_text())


def targets(name):
    """Map every labeled subject to its positive evidence or None for a control."""
    data = labels(name)
    if name == "open":
        result = {}
        for top, pins in data["tops"].items():
            for pin, site in pins["open"].items():
                # A token-pasted pin is open even though its site is null.
                result[f"{top}.{pin}"] = (data["declarations"][pin.split(".")[-1]], site)
            result.update({f"{top}.{pin}": None for pin in pins["connected"]})
        return result
    if name == "reduction":
        return {
            f"parity_pins.{src}.q[{bit}] -> parity_pins.u_{sink}.i": True if bit in bits else None
            for sink, sources in data.items() for src, bits in sources.items()
            for bit in range({"tx": 8, "cfg": 2}[src])
        }
    if name == "multidriver":
        return {f"top.{net}": span for net, span in data.items()}
    field = "lost" if name == "width" else "gaps"
    return {f"{SETS[name][1]}.u_{sink}.i": row if row[field] else None for sink, row in data.items()}


def subject(name, row):
    if name == "width":
        dest = row.get("dest", {})
        return f"{dest.get('instance')}.{dest.get('port')}"
    if name == "reduction":
        bits = row.get("source_bits", {})
        bit = bits.get("low") if bits.get("low") == bits.get("high") else "?"
        return f"{row['source'].split('[')[0]}[{bit}] -> {row['dest']}"
    return row["port"]


def exact(name, key, expected, row, report):
    if name == "reduction":
        source = key.split("[")[0]
        span = "[1:0]" if source == "parity_pins.cfg.q" else "[7:0]"
        return (row.get("kind") == "approximate" and row.get("dest_bits") == {"low": 0, "high": 0}
                and row.get("source") == source + span)
    if row.get("severity") != ("WARN" if name == "open" else "ERROR"):
        return False
    if name == "open":
        (line, column), site = expected
        if (row.get("file"), row.get("line"), row.get("column")) != ("pins.sv", line, column):
            return False
        if site is None:
            return "open_port" not in row
        return row.get("open_port") == {"file": "pins.sv", **site}
    if name == "undriven" or name.endswith("_gaps"):
        gaps = []
        for span in row.get("undriven_bits", []):
            low, high = span["low"], span["high"]
            if not 0 <= low <= high < 8:
                return False
            gaps.extend(range(low, high + 1))
        if name == "undriven":
            return sorted(gaps) == expected["gaps"] and "undriven_origins" not in row
        return sorted(gaps) == list(range(expected[0], expected[1] + 1))
    if name in ("multidriver", "array_drivers"):
        fixture = "conn_arrays/arrays.sv" if name == "array_drivers" else "conn_multidriver/packed.sv"
        low, high = expected
        sites = row.get("driver_sites", [])
        lines = (BENCH / fixture).read_text().splitlines()
        # Generated drivers share one spelling, but their instance paths differ.
        distinct = len({(s["line"], s["column"]) for s in sites}) == 2
        if key == "top.generated":
            distinct = {s.get("port") for s in sites} == {"top.gen[0].u.q", "top.gen[1].u.q"}
        if key == "top.block":
            distinct = {s.get("port") for s in sites} == {"top.writers[0].u.q", "top.writers[1].u.q"}
        return (
            row.get("driver_overlap") == [{"low": low, "high": high}]
            and len(sites) == 2 and distinct
            and max(s["low"] for s in sites) == low and min(s["high"] for s in sites) == high
            and all(s["file"] == Path(fixture).name and 1 <= s["line"] <= len(lines) and s["column"] > 0
                    and lines[s["line"] - 1][s["column"] - 1:].startswith(key.split(".")[-1]) for s in sites)
        )
    low, high = expected["lost"]
    driver = expected["driver"]
    net = expected.get("net", "a" if driver == "tx" else "b")
    narrowing = {"net": "packed_casts." + net, "width": low, "cast": expected.get("cast", True)}
    source = f"packed_casts.{driver}.q"
    if row.get("port") != source or f"bits [{high}:{low}] lost" not in row.get("detail", ""):
        return False
    # The bridge adds a second path for wrapped. Score only the original driver.
    pairs = []
    for edge in report["connections"]:
        if edge["dest"] != key + "[7:0]" or edge["source"].startswith("packed_casts.bridge."):
            continue
        if edge["source"] != source + "[7:0]" or edge["kind"] != "direct":
            return False
        src, dst = edge["source_bits"], edge["dest_bits"]
        if edge.get("narrowing") != (narrowing if src["low"] == 0 else None):
            return False
        size = src["high"] - src["low"] + 1
        if not 1 <= size <= 8 or dst["high"] - dst["low"] + 1 != size:
            return False
        pairs.extend((dst["low"] + bit, src["low"] + bit) for bit in range(size))
    lanes = reversed(expected["lanes_msb_first"])
    return sorted(pairs) == [(i, int(bit)) for i, bit in enumerate(lanes) if bit != "-"]


def score(name, reports):
    _, _, rule, unit = SETS[name]
    cases = targets(name)
    predictions = defaultdict(list)
    for report in reports:
        for row in report["issues" if rule else "connections"]:
            if not rule or row["type"] == rule:
                predictions[subject(name, row)].append((row, report))

    return score_findings(name, unit, cases, predictions)


def score_findings(name, unit, cases, predictions):
    wrong = []
    for key in sorted(k for k in predictions if cases.get(k) is not None):
        matches = predictions[key]
        try:
            if len(matches) == 1 and exact(name, key, cases[key], *matches[0]):
                continue
        except (KeyError, TypeError, AttributeError):
            # Malformed nested evidence cannot erase an identified finding.
            pass
        wrong.append(key)
    duplicates = sorted(k for k, rows in predictions.items() if len(rows) > 1)
    return counts(unit, cases, predictions, wrong, duplicates)


def counts(unit, cases, predictions, wrong, duplicates):
    positives = {k for k, value in cases.items() if value is not None}
    controls = cases.keys() - positives
    hits = positives.intersection(predictions)
    return {
        "unit": unit, "labels": len(cases), "positive": len(positives), "negative": len(controls),
        "tp": len(hits), "fn": len(positives - hits),
        "fp": len(controls.intersection(predictions)), "tn": len(controls.difference(predictions)),
        "missing": sorted(positives - hits), "extra": sorted(controls.intersection(predictions)),
        "unexpected": sorted(predictions.keys() - cases.keys()),
        "duplicates": duplicates,
        "evidence": {"checked": len(hits), "exact": len(hits) - len(wrong), "wrong": wrong},
    }


def array_scores(reports):
    result = {}
    for name, cases, predictions in array_cases.collect(reports):
        if name.endswith(("_gaps", "_drivers")):
            unit = "input" if name.endswith("_gaps") else "wire"
            result[name] = score_findings(name, unit, cases, predictions)
        else:
            selector = name == "loop_selectors"
            wrong, duplicates, bits = array_cases.bit_evidence(cases, predictions, selector)
            result[name] = counts("selector" if selector else "port-pair", cases, predictions, wrong, duplicates)
            result[name]["bits"] = bits
    return result


def analyze(binary, path, design, options=()):
    with tempfile.TemporaryDirectory() as out:
        cmd = [binary, "conn", path.name, "--top", design, *options, "--format", "json", "-o", out]
        proc = subprocess.run(cmd, cwd=path.parent, text=True, capture_output=True, check=False, timeout=30)
        report = Path(out) / "connect_report.json"
        if not report.is_file() or not 0 <= proc.returncode < 255:
            raise RuntimeError(f"{design} run failed ({proc.returncode}) {proc.stderr}")
        doc = json.loads(report.read_text())
        if (doc["top"] != design or len(doc["issues"]) != proc.returncode
                or len(doc["connections"]) != doc["summary"]["connections_analyzed"]):
            raise ValueError(f"Inconsistent report for {design}")
        return doc


def run(binary, name):
    rtl, top, _, _ = SETS[name]
    for design in [top] if top else labels(name)["tops"]:
        yield analyze(binary, BENCH / f"conn_{name}" / rtl, design)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--json", type=Path, metavar="FILE")
    args = parser.parse_args()
    binary = args.binary.resolve()
    datasets = {name: score(name, run(binary, name)) for name in SETS}
    datasets.update(array_scores({tag: analyze(binary, path, top, options)
                                  for tag, path, top, options in array_cases.designs()}))
    result = json.dumps({"tool": str(args.binary), "datasets": datasets}, indent=2)
    if args.json:
        args.json.write_text(result + "\n")
    else:
        print(result)
    summary = sys.stdout if args.json else sys.stderr
    print("Dataset         Unit         N  TP  FP  FN  TN  Evidence  Duplicates  Unlabeled"
          "  Bit hits  Extra  Precision  No ranges  Invalid", file=summary)
    for name, d in datasets.items():
        counts = " ".join(f"{d[k]:3}" for k in ("labels", "tp", "fp", "fn", "tn"))
        evidence = "{exact}/{checked}".format(**d["evidence"])
        bit_summary = ""
        if "bits" in d:
            bits = d["bits"]
            precision = "-" if bits["precision"] is None else f"{bits['precision']:.2%}"
            total = "{matched}/{expected}".format(**bits)
            bit_summary = (f"  {total:>8}  {len(bits['extra']):5}  {precision:>9}"
                           f"  {len(bits['unavailable']):9}  {len(bits['invalid']):7}")
        print(f"{name:15} {d['unit']:10} {counts}  {evidence:>8}  {len(d['duplicates']):10}  "
              f"{len(d['unexpected']):9}{bit_summary}", file=summary)


if __name__ == "__main__":
    main()
