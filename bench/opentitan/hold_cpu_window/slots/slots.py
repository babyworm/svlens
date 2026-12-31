"""Compare CPU dump and reset events in Verilator with the terminal SAT schedules."""

import argparse
import csv
import hashlib
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[3]))

from bench.opentitan.hold_cpu_reset import check, extract
from bench.opentitan.hold_cpu_window.terminal import terminal

CTRL = ("ps,cause,ip,clk_main_en,sys_src,cpu_up,armed,dump_capture,capture,"
        "first_reset,low_power,clk_status,ndmreset_req_q")
DRIVE = ("pad", "jump", "ndm", "write")
OBSERVE = ("id_valid", "updates", "old", "pins", "after", "stored")
SEEDS = (1, 3, 17)


def labels():
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    for row in rows:
        for key in DRIVE:
            row[key] = int(row[key])
    return rows


def check_data(row):
    old, pins, after, stored = (int(row[k], 16) for k in OBSERVE[2:])
    mask = (1 << 32) - 1
    changed = sum(1 << i for i in range(4) if ((old ^ pins) >> (32*i)) & mask)
    if changed != int(row["updates"], 2) or (pins >> 96) != ((old >> 64) & mask):
        raise ValueError("Incorrect FF updates or IF-to-ID handoff")
    target = (old >> 96) + (16 if row["jump"] else 8)
    if ((pins >> 64) & mask) != target or (pins & 1) or ((pins >> 32) & 3) != 1:
        raise ValueError("Unexpected next PC, MEPC alignment or byte offset")
    if int(row["id_valid"]) != 1 - row["jump"]:
        raise ValueError("Redirect must squash the sequential ID instruction")
    if after != (pins & ~((1 << 64) - 1) if row["ndm"] else pins):
        raise ValueError("Only the last address and MEPC clear on SYS reset")
    if stored != (pins if row["ndm"] and row["write"] else 0):
        raise ValueError("Expected pre-reset pins iff capture is enabled")


def prepare(out):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        if hashlib.sha256((extract.ROOT / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected RTL {path}")

    receiver, _ = terminal.prepare(out)
    # Keep the power and reset controls. Replace the collapsed MAIN ticks,
    # abstract fetch and fixed slot index with real clocks, CPU and readback.
    cpu = (check.HERE / "cpu.sv").read_text()

    def part(start, end):
        return cpu[cpu.index(start):cpu.index(end, cpu.index(start))]

    cut = part("    pwrmgr_pkg::pwr_rst_req_t", "    // While IP").replace(".fetch_en_o()", ".fetch_en_o(fetch)")
    cut += "    wire [2:0] other_roots = {3{ip}};\n    wire sys_src = pwr_o.rst_sys_src_n[1];\n"
    cut += part("    wire clk_io_div4_en;", "    // One eligible")
    cut += part("    wire scan_rst_ni", "    (* keep *) wire active")
    reset = (out / "reset.svh").read_text().replace("4'd2", "slot")
    (out / "control.svh").write_text(cut.replace('`include "reset.svh"', reset))
    (out / "status.sv").write_text(cpu[cpu.index("module status_filter"):])

    top = extract.HW / "top_earlgrey/rtl/autogen/top_earlgrey.sv"
    params = extract.lines(top, 747, 762).rstrip().removesuffix(",")
    params = params.replace("(IbexRegFile)", "(ibex_pkg::RegFileFF)").replace("(IbexICache)", "(1)")
    (out / "params.svh").write_text(extract.HEADER + params.replace("(SecureIbex)", "(1)") + "\n")
    return receiver


def build(out):
    rtl = extract.HW / "vendor/lowrisc_ibex/rtl"
    check.command(out, "build", [
        "verilator", "--binary", "--x-initial-edge", "--timing", "-j", "2", "--trace",
        "--trace-depth", "2", "--top-module", "slots", "-DSYNTHESIS", "-Wno-fatal",
        f"-I{extract.PRIM}", f"-I{extract.HW / 'dv/sv/dv_utils'}", "-I.",
        "-y", str(rtl), "-y", str(extract.GEN), "-y", str(extract.PRIM),
        "-y", str(extract.IP / "rstmgr/rtl"), "+libext+.sv",
        str(extract.PRIM / "prim_util_pkg.sv"), str(extract.PRIM / "prim_ram_1p_pkg.sv"),
        str(rtl / "ibex_pkg.sv"), "types.sv", "power.sv", "status.sv", str(HERE / "slots.sv"),
    ])


def reference(out, receiver, ndm, write):
    flags = check.BASE + " -set cpu_regwen_qs 1"
    if write:
        flags += " -set-at 30 reg_we 1"
    if ndm:
        flags += " -set-at 33 ndm 1"
    wave = terminal.query(out, f"sat-{ndm}-{write}", receiver, 36, flags, CTRL)
    if (not wave or wave["capture"][34] != ndm * write or any(wave["capture"][:34])
            or wave["dump_capture"][34] != ndm or wave["armed"][34] != write):
        raise ValueError("Missing reference control history")
    states = [[i+1, *(wave[k][i] for k in CTRL.split(","))] for i in range(35)]
    return states, [wave[k][35] for k in ("sys_src", "cpu_up", "armed")]


def compare(log, row, ref):
    history = [list(map(int, line.split()[1:])) for line in log.splitlines() if line.startswith("CTRL ")]
    [sample] = [line.split()[1:] for line in log.splitlines() if line.startswith("SAMPLE ")]
    if (history, list(map(int, sample[6:]))) != ref:
        raise ValueError(f"Mismatch with SAT reset/capture schedule for {row['name']}")
    observed = dict(row, **dict(zip(OBSERVE, sample[:6], strict=True)))
    check_data(observed)
    if observed != row:
        raise ValueError(f"Unexpected CPU data {observed}")
    return observed


def run(out):
    out.mkdir(parents=True, exist_ok=True)
    result = out / "results.csv"
    result.unlink(missing_ok=True)
    receiver = prepare(out)
    cases = labels()
    schedules = sorted({(r["ndm"], r["write"]) for r in cases})
    refs = {key: reference(out, receiver, *key) for key in schedules}
    build(out)
    rows = []
    for row in cases:
        for seed in SEEDS:
            name = f"{row['name']}-{seed}"
            trace = out / "slots.vcd"
            trace.unlink(missing_ok=True)
            log = check.command(out, name, [
                "obj_dir/Vslots", "+verilator+rand+reset+2", f"+verilator+seed+{seed}",
                *(f"+{key.upper()}={row[key]}" for key in DRIVE),
            ])
            observed = compare(log, row, refs[row["ndm"], row["write"]])
            if not trace.stat().st_size:
                raise ValueError(f"Missing VCD for {name}")
            trace.replace(out / f"{name}.vcd")
            rows.append(dict(observed, seed=seed))
    with result.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    run(parser.parse_args().output.resolve())
    print("Matched three SAT schedules and six CPU samples across three initializations.")
