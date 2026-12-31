"""Compare both data-hold models to the same fixed-period PDR reference.

FPR and precision use decided paths. Detection rate uses all reference
violations, including missing crossings. Undefined rates are JSON null.
"""

import argparse
import csv
import json
import math
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
PERIODS = (2000, 3000, 3200, 3500, 4000, 5000, 6000, 7000, 8000, 9000, 10000, 11000, 13000)
UNDECIDED = ("missing", "ambiguous", "unproven", "unsupported")


def read_labels(path):
    with path.open(newline="") as f:
        labels = list(csv.DictReader(f))
    expected = {(str(pb), ready) for pb in PERIODS for ready in ("free", "high")}
    keys = {(r["period_b_ps"], r["ready"]) for r in labels}
    if keys != expected or len(labels) != len(expected):
        raise ValueError("Expected each B period and ready setting exactly once")
    if Counter(r["data_hold"] for r in labels) != Counter(violated=17, proven=9):
        raise ValueError("Expected 17 violations and 9 proofs in the fixed PDR reference")
    for row in labels:
        pb = int(row["period_b_ps"])
        rotations = (10000 + pb) // math.gcd(10000, pb)
        setup = row["early"], row["period_a_ps"], row["rotations"], row["cover"]
        if setup != ("1", "10000", str(rotations), "reached"):
            raise ValueError(f"Unexpected stimulus or missing cover in {row}")
    return labels


def verdicts(crossings):
    matches = [c for c in crossings if c["source"] == "staged.data_a" and c["dest"] == "staged.data_b"]
    if len(matches) != 1:
        reason = "ambiguous" if matches else "missing"
        return reason, reason
    check = matches[0].get("hold_check") or {}
    free = check.get("status", "unsupported")
    if free == "conditional":
        free = "unproven"
    # A universal proof also covers every fixed edge order. A free-clock
    # violation needs its own scheduled witness before it can count again.
    if free != "violated":
        return free, free
    return free, (check.get("periodic") or {}).get("status", "unsupported")


def metrics(actual, predicted):
    if len(actual) != len(predicted):
        raise ValueError("Expected one outcome per reference case")
    pairs = Counter(zip(actual, predicted))
    tp, fp = pairs["violated", "violated"], pairs["proven", "violated"]
    tn, fn = pairs["proven", "proven"], pairs["violated", "proven"]
    undecided = {reason: predicted.count(reason) for reason in UNDECIDED}
    if tp + fp + tn + fn + sum(undecided.values()) != len(actual):
        raise ValueError("Unknown data-hold verdict")
    positives = actual.count("violated")
    return {
        "TP": tp, "FP": fp, "TN": tn, "FN": fn, **undecided,
        "FPR": fp / (fp + tn) if fp + tn else None,
        "precision": tp / (tp + fp) if tp + fp else None,
        "reference_positives": positives,
        "detection_rate": tp / positives if positives else None,
    }


def evaluate(binary, row):
    with tempfile.TemporaryDirectory() as tmp:
        sgdc = Path(tmp, "clocks.sgdc")
        clocks = ("current_design staged\nclock -name clk_a -period 10 -domain A\n"
                  f"clock -name clk_b -period {int(row['period_b_ps']) / 1000} -domain B\n")
        if row["ready"] == "high":
            clocks += "set_case_analysis -name ready -value 1\n"
        sgdc.write_text(clocks)
        cmd = [binary, "cdc", "--top", "staged", "-G", "Early=1", HERE / "staged.sv",
               "--sgdc", sgdc, "--data-hold-periodic", "--format", "json", "-o", tmp, "-q"]
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60, check=False)
        # Exit codes 0..254 count findings. Tool failures invalidate a run.
        report = Path(tmp, "cdc_report.json")
        if proc.returncode not in range(255) or not report.is_file():
            raise RuntimeError(f"svlens failed for {row} (exit {proc.returncode}): {proc.stderr}")
        return verdicts(json.loads(report.read_text())["crossings"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("svlens", help="path to the svlens executable")
    args = parser.parse_args()
    cases = read_labels(HERE / "sweep.csv")
    for row in cases:
        row["free_clock"], row["periodic"] = evaluate(args.svlens, row)
    actual = [r["data_hold"] for r in cases]
    print(json.dumps({
        "reference": "staged Early=1 fixed-period data-hold PDR",
        "free_clock": metrics(actual, [r["free_clock"] for r in cases]),
        "periodic": metrics(actual, [r["periodic"] for r in cases]),
        "cases": cases,
    }, indent=2))


if __name__ == "__main__":
    main()
