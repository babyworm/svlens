"""Emit masked-decode labels or check svlens against all ordered pairs."""
import argparse
import csv
import itertools
import json
import subprocess
import sys
import tempfile
from pathlib import Path

RTL = Path(__file__).with_name("mask_pair.sv").resolve()
PARAMS = ("MASK_A", "VALUE_A", "MASK_B", "VALUE_B")


def labels():
    # Ignore impossible decodes and masks that select every address.
    choices = [(m, v) for m in range(1, 8) for v in range(8) if (m & v) == v]
    for (ma, va), (mb, vb) in itertools.product(choices, repeat=2):
        common = next((a for a in range(8) if (a & ma) == va and (a & mb) == vb), None)
        yield (ma, va, mb, vb), common


def check(binary, params, common):
    rule = ("Ac_cdc01", "INFO") if common is None else ("Ac_cdc03", "CAUTION")
    flags = [arg for name, value in zip(PARAMS, params) for arg in ("-G", f"{name}={value}")]
    with tempfile.TemporaryDirectory() as tmp:
        cmd = [binary, "cdc", "--top", "mask_pair", RTL, *flags, "--strict", "--format", "json", "-o", tmp, "-q"]
        run = subprocess.run(cmd, capture_output=True, check=False, text=True, timeout=15)
        if run.returncode not in (0, 2):
            raise RuntimeError(f"{params} failed with status {run.returncode}\n{run.stderr}")
        rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
    actual = sorted((r["source"], r["dest"], r["rule"], r["category"]) for r in rows)
    expected = [(f"mask_pair.tx_{lane}", f"mask_pair.{lane}1", *rule) for lane in ("a", "b")]
    if actual != expected or run.returncode != 2 * (common is not None):
        raise ValueError(f"{params} common address {common}, expected {expected}, got {actual}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("svlens", nargs="?", type=Path, help="without a binary, write the labels as CSV")
    binary = parser.parse_args().svlens
    if binary:
        counts = [0, 0]
        for params, common in labels():
            check(binary.resolve(), params, common)
            counts[common is not None] += 1
        print(f"Verified {counts[0]} disjoint and {counts[1]} overlapping decode pairs.")
    else:
        output = csv.writer(sys.stdout, lineterminator="\n")
        output.writerow((*PARAMS, "overlap", "common_address"))
        for params, common in labels():
            output.writerow((*params, int(common is not None), common))
