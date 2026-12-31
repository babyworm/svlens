"""Prove the local co-sensitivity labels without reading any CDC tool output."""
import csv
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent


def check(row):
    pair, merge = int(row["pair"]), int(row["merge"])
    expected = int(row["expected_join"])
    script = (
        "read_verilog -sv csr_pair.sv csr_oracle.sv; "
        f"chparam -set PAIR {pair} -set MERGE {merge} csr_oracle; "
        "prep -top csr_oracle -flatten; check -assert; "
        "sat -set-def-inputs -prove exact 1 -verify; "
    )
    query = "sat -set-def-inputs -set joint 1 -show-inputs -show-outputs"
    proc = subprocess.run(["yosys", "-p", script + query], cwd=HERE, check=False, timeout=30,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if proc.returncode or "SAT proof finished - no model found: SUCCESS!" not in proc.stdout:
        raise RuntimeError(proc.stdout[-2000:])
    result = "model found:" if expected else "no model found."
    if "SAT solving finished - " + result not in proc.stdout:
        raise ValueError(f"Expected joint={expected} for {row}\n{proc.stdout[-900:]}")
    print(f"{row['fields']} merge={merge} joint={expected}")


if __name__ == "__main__":
    with (HERE / "csr_pair.csv").open() as table:
        for label in csv.DictReader(table):
            check(label)
