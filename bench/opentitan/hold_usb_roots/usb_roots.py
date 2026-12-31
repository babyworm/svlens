# SPDX-License-Identifier: MIT
"""Check reset, divider and gated edges in a local Earlgrey clock cone."""

import argparse
import csv
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
HW = HERE.parent / ".ot-src/hw"
GEN = HERE.parent / "filelists/generated/top_earlgrey"
PRIM = HW / "ip/prim/rtl"
PROFILES = ("asic_off", "ack_pulse")
with (HERE / "expected.csv").open(newline="") as stream:
    ROWS = list(csv.DictReader(stream))
DOMAINS = {row["event"]: row["domain"] for row in ROWS}


def expected(profile):
    return {row["event"]: list(map(int, row[profile].split())) for row in ROWS}


def parse(text):
    events = {name: [] for name in DOMAINS}
    last = (0, 0)
    lines = text.splitlines()
    if not lines or lines.pop() != "complete 38 32 16":
        raise ValueError("Missing final reset check or incomplete clock sequence")
    for line in lines:
        if line.startswith("VCD info: "):
            continue
        fields = line.split()
        if len(fields) != 3 or fields[0] != "event" or fields[1] not in DOMAINS:
            raise ValueError(f"Unexpected event {line!r}")
        name, edge = fields[1], int(fields[2])
        # The testbench sends one USB pulse after each even IO pulse.
        order = {"AON": (0, edge), "IO": (1, 2 * edge), "USB": (1, 4 * edge + 1)}
        position = order[DOMAINS[name]]
        if position < last or (events[name] and events[name][-1] == edge):
            raise ValueError(f"Out-of-order or duplicate {name} at {edge}")
        last = position
        events[name].append(edge)
    return events


def verify(profile, events):
    for name, wanted in expected(profile).items():
        if events.get(name) != wanted:
            raise ValueError(f"{profile} {name} on {DOMAINS[name]}: "
                             f"expected {wanted}, got {events.get(name)}")


def check(work):
    for profile in PROFILES:
        events = parse((work / f"{profile}.log").read_text())
        verify(profile, events)
        print(f"{profile} passed: system rises at IO {events['sys_rise']}, "
              f"{len(events['usb_rise'])} USB rises")


def simulate(work, bench=HERE / "roots.sv"):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        if hashlib.sha256((HERE.parent / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected RTL {name}")
    sources = [HW / "ip/rstmgr/rtl/rstmgr_por.sv", PRIM / "prim_clock_div.sv",
               PRIM / "prim_clock_gating_sync.sv"]
    sources += [GEN / f"prim_{module}.sv"
                for module in ("flop", "flop_2sync", "clock_mux2", "clock_buf", "clock_gating")]
    # Compile outside the checkout and discard the binary even on failure.
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        env = dict(os.environ, TMPDIR=str(Path(tmp).resolve()))
        subprocess.run(["iverilog", "-g2012", "-DSYNTHESIS", "-I", PRIM, "-s", "roots",
                        "-o", "sim", bench, *sources],
                       cwd=tmp, env=env, check=True, timeout=30)
        for profile in PROFILES:
            with (work / f"{profile}.log").open("x") as log:
                subprocess.run(["vvp", "sim", "+waves", f"+{profile}"], stdout=log,
                               cwd=tmp, env=env, check=True, timeout=30)
            (Path(tmp) / "roots.vcd").rename(work / f"{profile}.vcd")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--output", type=Path, help="save logs and VCDs in a new directory")
    group.add_argument("--check", type=Path, help="recheck two existing logs without RTL or tools")
    args = parser.parse_args()
    if args.check:
        check(args.check)
    elif args.output:
        args.output.mkdir(parents=True)
        simulate(args.output)
        check(args.output)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            simulate(Path(tmp))
            check(Path(tmp))


if __name__ == "__main__":
    main()
