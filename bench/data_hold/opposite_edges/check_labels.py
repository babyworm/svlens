"""Replay a single clock history in Icarus and prove every observed state using Yosys."""

import argparse
import csv
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import run
from bench.data_hold.opposite_edges.designs import NAMES, cases

CHECKS = {"before_p": 24500, "p": 25000, "opposite": 30000, "source": 31500, "c": 35000, "follow": 45000}
FLAGS = ("take", "dirty", "late", "changed")


def labels():
    with Path(__file__).with_name("labels.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if [r["case"] for r in rows] != list(NAMES):
        raise ValueError("Expected one row per case")
    return {row["case"]: row for row in rows}


def signals(case):
    if case.name == "direct_half":
        return ("data", "ack", "ack_n", "data_b")
    return ("src", "sel", "stage1", "stage2")


def schedule(case):
    # Drive every transition, including source falling edges. The mode changes off both clocks.
    half = case.name == "direct_half"
    times = {0, 100, 2100} if half else {0, 27000}
    times.update(range(3500, 45001, 7000))
    times.update(range(5000, 45001, 5000))
    frames = {}
    for t in sorted(times):
        a = int(3500 <= t % 14000 < 10500)
        b = (t // 5000) % 2
        if half:
            frames[t] = {"clk_a": a, "clk_b": b, "rst_n": int(not 100 <= t < 2100), "send": 1, "d": 1, "aux": 0}
        else:
            frames[t] = {"src_clk": a, "dst_clk": b ^ (case.name == "reverse"),
                             "src_i": int(case.name == "source_high" or t >= 27000), "sel_i": int(t >= 27000)}
    return frames


def testbench(case, frames):
    lines = ["`timescale 1ps/1ps", "module tb;"]
    for pin, value in frames[0].items():
        width = "[7:0] " if pin == "d" else ""
        lines.append(f"    logic {width}{pin} = {value};")
    lines.append("    wire [7:0] q; wire o;" if case.name == "direct_half" else "    wire q;")
    lines.extend([f"    {case.top} dut(.*);", "    initial begin",
                  '        $dumpfile("replay.vcd"); $dumpvars(0, tb);'])
    taps = ", ".join("dut." + s for s in signals(case))
    old = frames[0]
    previous = 0
    for t, frame in frames.items():
        if t:
            writes = " ".join(f"{k} = {v};" for k, v in frame.items() if old[k] != v)
            lines.append(f"        #{t-previous-1} {writes}")
        # Sample after the nonblocking assignments. Timestamps in the text name the driving event.
        lines.append(f'        #1 $display("event {t} %0d%0d%0d%0d", {taps});')
        old, previous = frame, t
    return "\n".join(lines + ["    end", "endmodule", ""])


def replay(site, case, row):
    frames = schedule(case)
    (site / "tb.sv").write_text(testbench(case, frames))
    run(site, "iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv", "tb.sv")
    text = run(site, "vvp", "sim")
    (site / "sim").unlink()
    (site / "replay.log").write_text(text)
    events = [line.split() for line in text.splitlines() if line.startswith("event ")]
    if [int(t) for _, t, _ in events] != list(frames):
        raise ValueError(f"{case.name}: incomplete replay")
    states = {int(t): state for _, t, state in events}
    for key, time in CHECKS.items():
        if any(want != "?" and got != want for got, want in zip(states[time], row[key], strict=True)):
            raise ValueError(f"{case.name} {key}: got {states[time]}, expected {row[key]}")
    p, c = states[CHECKS["p"]], states[CHECKS["c"]]
    before = states[CHECKS["source"]]
    dirty = any(s[0] != p[0] for t, s in states.items() if CHECKS["p"] < t < CHECKS["c"])
    if case.name == "direct_half":
        take, changed = before[1] != before[2], p[3] != c[3]
    else:
        take, changed = before[1] == "1", p[2] != c[2]
    flags = (take, dirty, take and dirty, changed)
    if tuple(map(int, flags)) != tuple(int(row[k]) for k in FLAGS) or flags[2:] != (case.late, case.changed):
        raise ValueError(f"{case.name}: wrong flags {flags}")


def query(frames, end):
    parts = [f"sat -seq {end}"]
    for i, frame in enumerate(frames[:end], 1):
        parts.extend(f"-set-at {i} {pin} {v}" for pin, v in frame.items())
    return " ".join(parts)


def prove(site, case, row):
    lines = ["read_verilog -sv top.sv", f"prep -top {case.top} -flatten", "clk2fflogic", "opt_clean"]
    frames = schedule(case)
    values = list(frames.values())
    # Require a model as well as rejecting every mismatch with arbitrary initial FF values.
    watch = " -show-ports" + "".join(f" -show {s}" for s in signals(case))
    lines.append(query(values, len(values)) + watch + " -dump_vcd sat.vcd")
    for name, time in CHECKS.items():
        end = list(frames).index(time) + 1
        expected = " ".join(f"-prove {s} {v}" for s, v in zip(signals(case), row[name], strict=True) if v != "?")
        lines.append(f"{query(values, end)} -prove-skip {end-1} {expected} -verify")
    models, proofs = 1, len(CHECKS)
    if case.name == "source_high":
        # FF2 before P can still reflect the initial selector. Its value after P is fixed.
        end = list(frames).index(CHECKS["before_p"]) + 1
        for q in (0, 1):
            lines.append(query(values, end) + f" -set-at {end} stage2 {q}")
            models += 1
        # A different phase puts the first launch after P. Neither prior value is specified by reset.
        cold = [{"src_clk": a, "dst_clk": b, "src_i": 1, "sel_i": 1}
                for a, b in ((0, 0), (0, 1), (1, 1), (1, 0), (0, 0), (0, 1))]
        for src in (0, 1):
            lines.append(query(cold, 6) + f" -set-at 2 src {src} -set-at 2 stage1 0"
                         f" -set-at 6 src 1 -set-at 6 stage1 1{watch} -dump_vcd cold_{src}.vcd")
            models += 1
    if case.name == "direct_half":
        # ack can take either value at P. The falling edge must copy it before the next rise.
        interval = [{"clk_b": b, "rst_n": 1} for b in (0, 1, 0)]
        for ack in (0, 1):
            base = query(interval, 3) + f" -set-at 2 ack {ack}"
            lines.extend([base, f"{base} -prove-skip 2 -prove ack {ack} -prove ack_n {ack} -verify"])
            models += 1
            proofs += 1
    (site / "proof.ys").write_text("\n".join(lines) + "\n")
    log = run(site, "yosys", "-Q", "-T", "proof.ys")
    (site / "proof.log").write_text(log)
    if (log.count("SAT solving finished - model found:") != models or
            log.count("SAT proof finished - no model found: SUCCESS!") != proofs):
        raise ValueError(f"{case.name}: incomplete proofs or missing models")
    return proofs, models


def verify(out):
    rows = labels()
    for case in cases():
        site = out / case.name
        site.mkdir(parents=True, exist_ok=True)
        (site / "top.sv").write_text(case.rtl)
        if case.sgdc:
            (site / "mode.sgdc").write_text(case.sgdc)
        replay(site, case, rows[case.name])
        proofs, models = prove(site, case, rows[case.name])
        print(f"{case.name} late={int(case.late)} changed={int(case.changed)} proofs={proofs} models={models}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, waveforms and SAT logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        verify(args.save or Path(tmp))
