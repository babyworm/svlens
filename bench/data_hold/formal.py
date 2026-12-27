"""Recompute the staged data-hold and delivery labels with ABC PDR."""

import csv
import math
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SPEC = """
[tasks]
prove
cover
[options]
prove: mode prove
cover: mode cover
cover: depth 36
timeout 45
[engines]
prove: abc pdr
cover: smtbmc z3
[script]
read_verilog -sv -formal {flags} staged.sv monitor.sv
prep -top monitor -flatten
formalff -declockgate
opt_clean
formalff -declockgate
opt -full
check -assert
[files]
staged.sv
monitor.sv
"""


def schedule(pa, pb):
    # With distinct edges, every offset is a rotation of one joint period.
    period = math.lcm(pa, pb)
    times = [(2 * t, "A") for t in range(0, period, pa)]
    times += [(2 * t + 1, "B") for t in range(0, period, pb)]
    return "".join(k for _, k in sorted(times))


def prove(out, key, word, early, ready):
    out.mkdir()
    for name in ("staged.sv", "monitor.sv"):
        (out / name).write_bytes((HERE / name).read_bytes())
    bits = "".join("1" if x == "A" else "0" for x in reversed(word))
    flags = f"-D LENGTH={len(word)} -D SCHEDULE={len(word)}'b{bits} -D EARLY={early} -D ALWAYS_READY={int(ready == 'high')}"
    if key == "delivery":
        flags += " -D DELIVERY"
    (out / "check.sby").write_text(SPEC.format(flags=flags))
    with (out / "log").open("w") as log:
        result = subprocess.run(["sby", "-j", "2", "check.sby"], cwd=out, stdout=log, stderr=subprocess.STDOUT,
                       check=False, timeout=120)
    if result.returncode not in (0, 2):
        raise RuntimeError((out / "log").read_text()[-1200:])
    status = (out / "check_prove/status").read_text().split()[0]
    if (out / "check_cover/status").read_text().split()[0] != "PASS":
        raise ValueError(f"No traffic witness in {out}")
    if (status, result.returncode) not in {("PASS", 0), ("FAIL", 2)}:
        raise RuntimeError((out / "log").read_text()[-1200:])
    if status == "FAIL" and not (out / "check_prove/engine_0/trace.vcd").is_file():
        raise ValueError(f"Missing counterexample in {out}")
    return {"PASS": "proven", "FAIL": "violated"}[status]


def run(out):
    rows = []
    for pb, ready in ((13000, "free"), (4000, "free"), (2000, "free"), (2000, "high")):
        word = schedule(10000, pb)
        for early in ("0", "1"):
            row = {"early": early, "period_a_ps": "10000", "period_b_ps": str(pb),
                   "ready": ready, "rotations": str(len(word))}
            for key in ("data_hold", "delivery"):
                row[key] = prove(out / f"{pb}_{ready}_{early}_{key}", key, word, early, ready)
            rows.append(row)
    return rows


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        records = run(Path(tmp))
    writer = csv.DictWriter(sys.stdout, list(records[0]), lineterminator="\n")
    writer.writeheader()
    writer.writerows(records)
