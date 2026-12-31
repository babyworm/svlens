"""Measure direct-copy truth tables after each asynchronous reset."""

import csv
import itertools
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def check(high):
    with tempfile.TemporaryDirectory() as tmp:
        binary = Path(tmp, "replay")
        opts = ["-DHIGH"] if high else []
        subprocess.run(["iverilog", "-g2012", "-s", "replay", *opts, "-o", binary, "reset_copy.sv", "replay.sv"],
                       check=True, cwd=ROOT, timeout=30)
        data = subprocess.check_output(["vvp", binary], text=True, timeout=30).splitlines()
    table = {}
    for line in data:
        mode, reset, sample, q = map(int, line.split())
        if (mode, reset, sample) in table or q not in range(16):
            raise ValueError(line)
        table[mode, reset, sample] = q
    if set(table) != set(itertools.product(range(6), range(16), range(32))):
        raise ValueError("Incomplete truth table")
    with (ROOT / "labels.csv").open() as file:
        rows = list(csv.DictReader(file))
    if [int(row["mode"]) for row in rows] != list(range(6)):
        raise ValueError("Missing mode")
    originals = {tuple((i >> bit) & 1 for i in range(32)) for bit in range(4)}
    for row, reset in itertools.product(rows, range(16)):
        word = [table[int(row["mode"]), reset, i] for i in range(32)]
        copied = all(tuple((x >> bit) & 1 for x in word) in originals for bit in range(4))
        if int(copied) != int(row["direct"]):
            raise ValueError((high, row, reset, word))


if __name__ == "__main__":
    for polarity in (False, True):
        check(polarity)
    print("Verified 192 reset and data-path cases across 6,144 samples.")
