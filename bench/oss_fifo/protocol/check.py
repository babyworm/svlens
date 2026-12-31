#!/usr/bin/env python3
"""Run Verilator on the exact default and write_when_full inputs from bench/oss_fifo."""
import argparse
from pathlib import Path
import subprocess
import tempfile
from ..run import source, write_when_full

ROOT = Path(__file__).resolve().parent


def run(name, data):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "afifo.v").write_text(data)
        build = ["verilator", "--binary", "--timing", "--timescale", "1ns/1ps", "-j", "4",
                 "--top-module", "fifo_check", "afifo.v", ROOT / "fifo_check.sv"]
        subprocess.run(build, cwd=tmp, stdout=subprocess.DEVNULL, timeout=120, check=True)
        sim = subprocess.run(["obj_dir/Vfifo_check"], cwd=tmp, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, timeout=15)
    print(name, sim.returncode, sim.stdout, sep="\n")
    expected = 0 if name == "default" else 1
    if (sim.stdout.count("RESET empty=1 full=0") != 2 or
            "EMPTY_READ first=aaaa" not in sim.stdout or
            "RECOVERY read=1234 empty=1" not in sim.stdout or
            "FILLED accepted=9 empty=0 full=1" not in sim.stdout or
            f"DRAINED reads=9 empty=1 full=0 mismatches={expected}" not in sim.stdout):
        raise RuntimeError(f"incomplete run or unexpected result for {name}")
    if expected:
        if (sim.returncode == 0 or "FIFO_ORDER" not in sim.stdout or
                "MISMATCH expected=1001 observed=dead" not in sim.stdout):
            raise RuntimeError("mutant failed to reproduce the intended overwrite")
    elif sim.returncode:
        raise RuntimeError("upstream FIFO failed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, help="offline directory with afifo.v")
    args = parser.parse_args()
    subprocess.run(["verilator", "--version"], check=True)
    data = source("afifo", args.source_dir)
    run("default", data)
    run("write_when_full", write_when_full(data))
    print("PASS upstream ordered, mutant overwrite detected")
