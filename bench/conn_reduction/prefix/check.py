"""Check the complete binary support of eight four-lane recurrences."""

import csv
import itertools
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def check():
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp, "sample")
        subprocess.run(["iverilog", "-g2012", "-s", "sample", "-o", exe, "sample.sv", "prefix.sv"],
                       cwd=ROOT, capture_output=True, check=True, timeout=20)
        data = subprocess.check_output(["vvp", exe], text=True, timeout=20)
    table = {}
    for line in data.splitlines():
        mode, value, result = map(int, line.split())
        if (mode, value) in table or result not in range(16):
            raise ValueError(line)
        table[mode, value] = result
    if set(table) != set(itertools.product(range(8), range(16))):
        raise ValueError("Incomplete truth table")
    with (ROOT / "labels.csv").open() as f:
        rows = list(csv.DictReader(f))
    if [int(row["mode"]) for row in rows] != list(range(8)):
        raise ValueError("Missing mode")
    positives = 0
    for mode, row in enumerate(rows):
        for dst in range(4):
            inputs = {src for src in range(4) if any(
                (table[mode, x] ^ table[mode, x ^ (1 << src)]) & (1 << dst) for x in range(16)
            )}
            expected = {int(s) for s in row[f"bit{dst}"] if s != "-"}
            if inputs != expected:
                raise ValueError((mode, dst, inputs, expected))
            positives += len(inputs)
    print(f"Verified {positives} dependencies and {128 - positives} unrelated pairs in eight modes.")


if __name__ == "__main__":
    check()
