"""Replay the Earlgrey USB crossing with AST clock validity or timed ASIC clock sources."""

import argparse
import csv
import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_usb_ast import ast_wave as wave
from bench.opentitan.hold_usb_clocks import usb_clocks as clocks
from bench.opentitan.hold_usb_idle.usb_idle import require

HW = HERE.parent / ".ot-src/hw"
AST = HW / "top_earlgrey/ip/ast/rtl"
GEN = HERE.parent / "filelists/generated/top_earlgrey"
SENSORS = "sys_clk io_clk usb_clk"
TIMED = ("ast_bhv_pkg vcc_pok vcaon_pok vcmain_pok vio_pok rglts_pdm_3p3v "
         "aon_osc aon_clk sys_osc sys_clk io_osc io_clk usb_osc usb_clk")


def check_sources():
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        actual = hashlib.sha256((HERE.parent / path).read_bytes()).hexdigest()
        require(actual == digest, f"Unexpected source {path}")


def labels(experiment):
    with (HERE / f"{experiment}.csv").open() as f:
        rows = list(csv.DictReader(f))
    require(rows and len({r["name"] for r in rows}) == len(rows), "Empty or duplicate AST profiles")
    return rows


def write_rows(path, rows):
    with path.open("w", newline="") as f:
        writer = csv.DictWriter(f, rows[0].keys(), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def valid_harness(tb, ast):
    # Reuse the existing stimulus and raw clocks at the oscillator boundary.
    tb[9] = "wire [4:0] pwrmgr_ast_rsp_i;\n"
    body = """
    logic main_pok, slow_valid = 0;
    initial #0 main_pok = 0;
    always @(negedge clk_aon_i) if (rst_ni) begin
      main_pok <= pwrmgr_ast_req_o[6] && mode != "wait_main";
      slow_valid <= pwrmgr_ast_req_o[3];
    end
    assign pwrmgr_ast_rsp_i[0] = main_pok;
    assign pwrmgr_ast_rsp_i[4] = slow_valid;
    """
    stubs = ""
    for domain, raw, bit, first, last in (("sys", "main", 2, 275, 285), ("io", "io", 1, 355, 364),
                                          ("usb", "usb", 0, 299, 310)):
        instance = "".join(ast[first-1:last])
        pins = {
            "vcaon_pok_h": "1'b1", "vcmain_pok": "main_pok", f"rst_{domain}_clk_n": "main_pok",
            "scan_mode": "1'b0", "scan_reset_n": "1'b1", "usb_ref_val_i": "1'b0",
            "usb_ref_pulse_i": "1'b0", "clk_src_sys_jen_i": "1'b0",
            f"clk_src_{domain}_en_i": f"pwrmgr_ast_req_o[{bit}]",
            f"clk_src_{domain}_val_o": f"pwrmgr_ast_rsp_i[{bit+1}]", f"clk_src_{domain}_o": "buffered_" + raw,
        }
        for pin, value in pins.items():
            instance = instance.replace(f"( {pin} )", f"( {value} )")
        body += f"wire buffered_{raw};\n" + instance
        source = (AST / f"{domain}_osc.sv").read_text()
        header = source[source.index(f"module {domain}_osc "):].split(");", 1)[0]
        stubs += f"{header});\nassign {domain}_clk_o = replay.clk_{raw}_i;\nendmodule\n"
    return "".join(tb[:54]) + body + "".join(tb[57:]) + stubs


def build(work, dut, experiment, static=False):
    tb = (clocks.HERE / "replay.sv").read_text().splitlines(keepends=True)
    ast = (AST / "ast.sv").read_text().splitlines(keepends=True)
    sources = []
    harness = clocks.HERE / "replay.sv"
    if experiment == "valid":
        harness = work / "valid.sv"
        harness.write_text(valid_harness(tb, ast))
        sources = SENSORS.split()
    elif experiment == "timed":
        # The hashes pin these ranges. Source text stays in the private build directory.
        (work / "dut_pins.svh").write_text("".join(tb[10:32]))
        (work / "boot_checks.svh").write_text("".join(tb[57:89]))
        (work / "ast_power.svh").write_text("".join(ast[145:364] + ast[633:636]))
        harness = HERE / "timed.sv"
        sources = TIMED.split()
    scale = work / "scale.sv"
    scale.write_text("`timescale 1ns/1ps\n")
    cmd = ["iverilog", "-g2012", "-s", "replay", "-I", work, "-I", HW / "ip/prim/rtl"]
    if static:
        cmd.append("-DSTATIC_PAD")
    rtl = [AST / f"{name}.sv" for name in sources]
    primitives = [GEN / f"{name}.sv" for name in ("prim_flop", "prim_flop_2sync", "prim_clock_buf")]
    subprocess.run([*cmd, "-o", "sim.vvp", scale, *rtl, *primitives, dut, harness],
                   cwd=work, check=True, timeout=30)


def simulate(work, out, name, args=()):
    with (out / f"{name}.log").open("w") as log:
        subprocess.run(["vvp", work / "sim.vvp", f"+mode={name}", *args], cwd=out,
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=30)
    return out / f"{name}.vcd"


def compare(path, original, row, result):
    # Dump IDs can change between builds. Compare timestamped values by name.
    names = wave.signals(original) - {"pwrmgr_ast_rsp_i"}
    require(len(names) == 62, "Unexpected baseline probe set")
    same_raw = wave.signature(original, wave.RAW) == wave.signature(path, wave.RAW)
    old_sig, new_sig = (wave.signature(p, names) for p in (original, path))
    bus = [d["pwrmgr_ast_rsp_i"] for _, d in wave.updates(original, {"pwrmgr_ast_rsp_i"}) if d]
    result["comparison"] = wave.relation(same_raw, old_sig == new_sig, (int(bus[-1], 2) >> 1) & 1,
                                         result["final_usb_valid"])
    if result["comparison"] == "same":
        clocks.check_vcd(path, row)
    elif result["comparison"] == "forced_low":
        # The supplied clock continues to run. The real synchronizer acknowledges it.
        clocks.check_vcd(path, next(r for r in clocks.labels() if r["name"] == "before"))
    else:
        # Without any incoming USB edge the slow FSM never requests IP clocks.
        waiting = next(r for r in clocks.labels() if r["name"] == "wait_valid")
        blocked = {**waiting, "name": "no_usb_edges"}
        events, windows = clocks.decode(path, blocked, clocks.START, clocks.WINDOW, clocks.SYS_PHASE)
        require(not events and not windows, "Clocks passed despite missing USB valid")
    return old_sig, new_sig


def check_row(label, result):
    observed = {"name": label["name"], **{k: str(v) for k, v in result.items()}}
    require(observed == label, f"{label['name']} expected {label}, observed {observed}")
    return {key: observed[key] for key in label}


def run(dut, out, experiment):
    out.mkdir()
    rows, timing, windows = [], [], []
    profiles = labels(experiment)
    base = {row["name"]: row for row in clocks.labels()}
    if experiment == "valid":
        require({row["name"] for row in profiles} == base.keys(), "Profile sets differ")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        build(work, dut, experiment)
        baseline = work / "baseline"
        if experiment == "valid":
            baseline.mkdir()
            build(baseline, dut, "baseline")
        for label in profiles:
            name = label["name"]
            args = []
            simulator = work
            if experiment == "valid":
                row = base[name]
                clocks.replay(baseline, row)
                args = [f"+phase={row['phase']}", f"+high={row['high']}"]
            elif name == "static_pad":
                simulator = work / "static"
                simulator.mkdir()
                build(simulator, dut, experiment, static=True)
            path = simulate(simulator, out, name, args)
            result, times, captures = wave.measure(path, timed=experiment == "timed")
            if experiment == "valid":
                old, new = compare(path, baseline / f"{name}.vcd", base[name], result)
                times.update(baseline_sha256=old, valid_sha256=new)
            rows.append(check_row(label, result))
            timing.append({"name": name, **times})
            windows.extend((name, *capture) for capture in captures)
    write_rows(out / "observed.csv", rows)
    keys = ["name", *sorted(set().union(*(r.keys() for r in timing)) - {"name"})]
    write_rows(out / "timing.csv", [{k: r.get(k, "") for k in keys} for r in timing])
    with (out / "windows.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("name", "previous_ps", "changes_ps", "capture_ps", "usb_edges", "old1", "new1", "new2"))
        writer.writerows(windows)
    print(f"PASS {experiment} with {len(rows)} profiles")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dut", type=Path, required=True, help="dut.v from hold_usb_clocks")
    parser.add_argument("--output", type=Path, required=True, help="new output directory")
    parser.add_argument("--experiment", choices=("valid", "timed", "both"), default="valid")
    args = parser.parse_args()
    check_sources()
    dut = args.dut.resolve(strict=True)
    out = args.output.resolve()
    out.mkdir(parents=True)
    (out / "dut.sha256").write_text(hashlib.sha256(dut.read_bytes()).hexdigest() + "  dut.v\n")
    for experiment in ("valid", "timed") if args.experiment == "both" else (args.experiment,):
        run(dut, out / experiment, experiment)


if __name__ == "__main__":
    main()
