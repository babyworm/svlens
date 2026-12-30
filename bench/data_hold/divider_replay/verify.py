# SPDX-License-Identifier: MIT
"""Independently check reachability, invariants and settled RTL observations."""

import argparse
import subprocess
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .circuits import CASES, HERE, emit, labels
else:
    from circuits import CASES, HERE, emit, labels


def command(args, work, log):
    with (work / log).open("w") as stream:
        subprocess.run(args, cwd=work, stdout=stream, stderr=subprocess.STDOUT, timeout=90, check=True)
    return (work / log).read_text()


def witness(work, name, defines, label):
    # A cover and a safety property have separate queries. The cover's final
    # state and predicates never restrict the proof.
    fixed = CASES[name].fixed
    mode = f"-set {fixed} 0" if fixed else ""
    reset = " ".join(f"-set-at {i} {pin} 0" for i in (1, 2) for pin in ("rst_n", "p", "s", "ext"))
    goal = {
        "changed": "-set-at 14 dst_q 3",
        "no_edge": "",
        "no_load": "-set-at 14 saw_edge 1",
        "ordered": "-set-at 14 saw_load 1",
    }[label]
    script = f"""read_verilog -sv -formal -DPROBE {defines} ../top.sv
prep -top {name}
clk2fflogic
opt -full
check -assert
sat -seq 14 -set-def-inputs -set-init-def -set rst_n 1 {reset} {mode} -set-at 14 src_q 3 {goal} -show p,s,ext,rst_n,div_rst_n,d,stop,go,src_q,dst_q,saw_edge,saw_load -dump_vcd cover.vcd
"""
    (work / "cover.ys").write_text(script)
    vcd = work / "cover.vcd"
    vcd.unlink(missing_ok=True)
    log = command(["yosys", "-Q", "-s", "cover.ys"], work, "cover.log")
    if "SAT solving finished - model found:" not in log or not vcd.stat().st_size:
        raise ValueError(f"Missing reachability witness in {work}")


def prove(work, name, defines, label):
    fixed = CASES[name].fixed
    mode = f"assume (!{fixed});" if fixed else ""
    extra = {"no_edge": "assert (!saw_edge);", "no_load": "assert (!saw_load);", "ordered": ""}[label]
    # Data can only accumulate bits after reset. A successful capture
    # following any source change would leave dst_q nonzero.
    (work / "property.svh").write_text(f"""reg [1:0] boot = 0;
always @($global_clock) if (boot != 2) boot <= boot + 1;
always @* begin
    assume (rst_n == (boot == 2));
    if (boot != 2) assume (!p && !s && !ext);
    {mode}
    if (boot == 2) begin
        assert (dst_q == 0);
        {extra}
    end
end
""")
    (work / "safety.sby").write_text(f"""[options]
mode prove
multiclock on
timeout 60
[engines]
abc pdr
[script]
read_verilog -formal -sv -DPROBE -DPROVE {defines} top.sv
prep -top {name}
[files]
../top.sv
property.svh
""")
    log = command(["sby", "-f", "safety.sby"], work, "safety.log")
    if "DONE (PASS, rc=0)" not in log:
        raise ValueError(f"No proof in {work}")


def simulate(work, name, cut, label):
    args = ["iverilog", "-g2012", "-DPROBE", f"-DDUT={name}", "-s", "tb", "-o", "sim"]
    if cut:
        args.append("-DCUT")
    command([*args, "../top.sv", str(HERE / "replay.sv")], work, "iverilog.log")
    go = int(CASES[name].fixed != "go")
    wave = work / "rtl.vcd"
    wave.unlink(missing_ok=True)
    log = command(["vvp", "sim", f"+GO={go}"], work, "vvp.log")
    (line,) = (s for s in log.splitlines() if s.startswith("END "))
    # Sticky evidence of a leaf edge, an enabled load, final source and FF1.
    actual = tuple(map(int, line.split()[1:]))
    expected = {
        "changed": (1, 1, 3, 3),
        "no_edge": (0, 0, 3, 0),
        "no_load": (1, 0, 3, 0),
        "ordered": (1, 1, 3, 0),
    }[label]
    if actual != expected or not wave.stat().st_size:
        raise ValueError(f"Unexpected RTL evidence in {work}: {actual}")


def verify(out):
    for name, row in labels().items():
        case = emit(out, name)
        for mode, defines in (("pre", ""), ("settled", "-DSETTLED"), ("cut", "-DSETTLED -DCUT")):
            work = case / mode
            work.mkdir(exist_ok=True)
            label = "changed" if mode == "cut" else row[mode]
            witness(work, name, defines, label)
            if label != "changed":
                prove(work, name, defines, label)
            if mode != "pre":
                simulate(work, name, mode == "cut", label)
        print(name, row["pre"], row["settled"], "verified", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    verify(parser.parse_args().output)
