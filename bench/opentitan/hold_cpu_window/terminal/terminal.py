"""Prove the CPU dump/reset boundary and check the real slot after a sample."""

import argparse
import csv
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[3]))

from bench.opentitan.hold_cpu_reset import check, extract

# The first five are negated properties. Scan and stale are deliberate controls.
CONTROL = {
    "reset_base": (1, "-set power_n 0 -set inv 0"),
    "induction": (2, "-set-at 1 inv 1 -set-at 2 inv 0"),
    "request": (1, "-set inv 1 -set low_power 0 -set dump_capture 1 -set rv 0"),
    "source": (2, "-set scan 0 -set-at 1 rv 1 -set-at 2 sys_src 1"),
    "leaf": (1, "-set scan 0 -set sys_src 0 -set cpu_up 1"),
    "scan": (2, ("-set scan 1 -set scan_rst_ni 1 -set cpu_up 1 -set inv 1 -set low_power 0 "
                 "-set-at 1 rv 1 -set-at 1 cause 0 -set-at 1 capture 1")),
    "stale": (4, ("-set power_n 1 -set local_rst_n 1 -set scan 0 -set cpu_up 1 -set sys_src 1 "
                   "-set ps 8 -set cause 2 -set syq 0 -set clk_status 1 -set low_entry 0 -set reset_reqs 0 "
                   "-set ndm 0 -set low_power 0 -set first_reset 0 -set-at 1 armed 0 "
                   "-set reg_we 0 -set-at 2 reg_we 1 -set reg_addr 24 -set reg_wdata 1 "
                   "-set cpu_regwen_qs 1 -set reg_error 0")),
}
SHOW = "ps,cause,syq,low_power,inv,rv,sys_src,cpu_up,first_reset,armed,dump_capture,capture,reg_we"
SCHEDULES = ("quiet", "locked", "ndm", "late", "stall", "power")


def prepare(out):
    prefix = extract.prepare(out)
    top = extract.HW / "top_earlgrey/rtl/autogen/top_earlgrey.sv"
    if (extract.lines(top, 1718, 1777).count(".clk_i (clkmgr_aon_clocks.clk_io_div4_powerup)") != 2
            or ".rst_ni (rst_ni)" not in extract.lines(top, 1777, 1777)):
        raise ValueError("Unexpected controller clocks or slot reset")
    # Use the exact SYS leaf, with the same scan selection as the controller.
    r = extract.TOP / "rstmgr/rtl/autogen/rstmgr.sv"
    leaf = extract.lines(r, 390, 391) + extract.lines(r, 395, 412)
    leaf = leaf.replace("resets_o.rst_sys_n[Domain0Sel]", "cpu_up")
    leaf = leaf.replace("leaf_rst_scanmode[7]", "rst_ctrl_scanmode")
    (out / "leaf.svh").write_text(extract.HEADER + leaf)

    cpu = check.HERE / "cpu.sv"
    rtl = cpu.read_text()
    lo = rtl.index("    assign bad =")
    (out / "receiver.sv").write_text(rtl[:lo] + (HERE / "monitor.svh").read_text() + rtl[rtl.index("endmodule", lo):])
    receiver = prefix.replace(str(cpu), "receiver.sv") + check.FRONT
    control = prefix.replace("--top cpu", "--top control").replace(str(cpu), str(HERE / "control.sv"))
    return receiver, control + check.FRONT.replace("-top cpu", "-top control")


def yosys(out, name, text):
    script = name + ".ys"
    (out / script).write_text(text)
    return check.command(out, name, ["yosys", "-m", "slang", "-Q", "-s", script])


def query(out, name, front, steps, flags, show):
    for suffix in ("json", "vcd"):
        (out / f"{name}.{suffix}").unlink(missing_ok=True)
    log = yosys(out, name, front + f"sat -seq {steps} -set-init-def -set-def-inputs {flags} "
                f"-show {show} -dump_json {name}.json -dump_vcd {name}.vcd\n")
    if "SAT solving finished - no model found." in log:
        return None
    if "SAT solving finished - model found:" not in log or not (out / f"{name}.vcd").stat().st_size:
        raise ValueError(f"Missing witness for {name}")
    data = json.loads((out / f"{name}.json").read_text())["signal"]
    names = set(show.split(","))
    wave = {s["name"]: check.timeline(s) for s in data if s["name"] in names}
    if wave.keys() != names or any(len(col) != steps for col in wave.values()):
        raise ValueError(f"Incomplete waveform for {name}")
    return wave


def sample(wave, step, *, slot=True):
    if step < 1 or any(len(values) <= step for values in wave.values()):
        raise ValueError("Need a pre-edge sample and the next observation")
    i = step - 1
    dump, capture = wave["dump_capture"][i], wave["capture"][i]
    if not wave["cpu_up"][i] or not wave["sys_src"][i] or capture != (wave["armed"][i] and dump):
        raise ValueError("Unexpected CPU reset or capture enable before the edge")
    stored = ""
    if slot:
        stored = wave["stored"][step]
        if stored != (wave["incoming"][i] if capture else wave["stored"][i]):
            raise ValueError("Post-edge slot disagrees with the pre-edge data or enable")
    return step, wave["low_power"][i], dump, capture, wave["sys_src"][step], wave["cpu_up"][step], stored


def run(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    receiver, control = prepare(out)
    (out / "cpu.aig").unlink(missing_ok=True)
    yosys(out, "terminal", receiver + check.AIG)
    log = check.command(out, "pdr", ["yosys-abc", "-c", "read_aiger cpu.aig; pdr"])
    if "Property proved." not in log:
        raise ValueError("The reset-history proof failed")
    blank = ("",) * 7
    results = [("terminal", "pdr_pass", *blank)]
    for name, (steps, flags) in CONTROL.items():
        wave = query(out, name, control, steps, flags, SHOW)
        if name == "stale" and (not wave or any(wave["inv"])):
            raise ValueError("Missing inconsistent initial-state control")
        values = sample(wave, steps - 1, slot=False) if wave and name in ("scan", "stale") else blank
        results.append((name, "sat" if wave else "unsat", *values))

    with (check.HERE / "expected.csv").open() as f:
        schedules = {row["name"]: {k: int(v) for k, v in row.items() if k != "name"} for row in csv.DictReader(f)}
    for name in SCHEDULES:
        row = schedules[name]
        flags = (f"{check.BASE} -set-at {row['arm']} reg_we 1 "
                 f"-set cpu_regwen_qs {int(name != 'locked')} {check.CASES[name]}")
        wave = query(out, name, receiver, row["step"] + 1, flags, ",".join(check.SHOW))
        if not wave:
            raise ValueError(f"Missing {name} schedule")
        check.verify_trace(out / f"{name}.json", row)
        results.append((name, "sat", *sample(wave, row["step"])))
    with (HERE / "expected.csv").open() as f:
        header, *expected = csv.reader(f)
    if [list(map(str, row)) for row in results] != expected:
        raise ValueError(f"Unexpected terminal evidence: {results}")
    with (out / "results.csv").open("w", newline="") as f:
        csv.writer(f, lineterminator="\n").writerows([header, *results])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    run(args.output.resolve())
    print("Verified one PDR proof, five SAT exclusions and eight SAT controls.")
