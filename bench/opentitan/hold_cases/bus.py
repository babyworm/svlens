"""Check accepted writes using the unmodified Earlgrey power-manager IP."""

import argparse
import csv
import hashlib
import subprocess
from pathlib import Path

from extract import HERE, extract

FILELIST = HERE.parent / "filelists/top_earlgrey.f"


def check(out, design=None):
    out.mkdir(parents=True, exist_ok=True)
    labels = out / "bus.csv"
    labels.unlink(missing_ok=True)
    root = HERE.parent / ".ot-src"
    endpoints, _ = extract(root)
    for record in (HERE / "bus.sha256").read_text().splitlines():
        digest, path = record.split()
        if hashlib.sha256((root / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected bus input {path}")
    (out / "bus.sv").write_text(design or (HERE / "bus.sv").read_text())
    link = out / "earlgrey.f"
    if not link.exists():
        link.symlink_to(FILELIST.resolve())
    if link.resolve() != FILELIST.resolve():
        raise ValueError("Unexpected filelist")
    settings = "-seq 23 -prove-skip 22 -set-def-inputs"
    # Drive the request before each rising edge and keep it through
    # that edge. clk2fflogic samples the preceding frame.
    operations = {3: 1, 7: 2, 11: 3, 19: 4}
    for t in range(1, 24):
        for name, value in (
            ("rst_ni", t > 1),
            ("clk_i", t in (3, 5, 7, 9, 11, 13, 19, 21)),
            ("clk_slow_i", t in (15, 17, 23)),
            ("command", operations.get(t if t % 2 else t + 1, 0)),
        ):
            settings += f" -set-at {t} {name} {int(value)}"
    script = """read_slang --top bus_check --single-unit --ignore-assertions -F earlgrey.f bus.sv
prep -top bus_check -flatten
clk2fflogic
opt_clean
check -assert
"""
    for bank in range(3):
        for late in (1, 0):
            script += f"sat -verify -prove ok 1 -set late {late} -set bank {bank} {settings}\n"
    (out / "bus.ys").write_text(script)
    with (out / "bus.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-m", "slang", "-s", "bus.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=150,
        )
    if (out / "bus.log").read_text().count(
        "SAT proof finished - no model found: SUCCESS!"
    ) != 6:
        raise ValueError("Missing early or late transaction")
    top = "top_earlgrey.u_pwrmgr_aon"
    with labels.open("w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["source", "dest", "bit", "early", "late"])
        for name, dest, bit in endpoints:
            w.writerow(
                [f"{top}.u_reg.{name}.q", f"{top}.i_cdc.{dest}", bit, "held", "changed"]
            )


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("out", type=Path)
    check(cli.parse_args().out)
