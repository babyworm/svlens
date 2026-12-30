"""Check previous-value dependence independently of any CDC analyzer."""

import argparse
import csv
import json
import subprocess
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .designs import cases
else:
    from designs import cases


def labels(suite):
    with Path(__file__).with_name("labels.csv").open() as stream:
        rows = list(csv.reader(stream))
    expected = [["form", "order", "mode", "stage2_d", "stages"]]
    for case in suite:
        prior = "current_d" if case.stages == 1 else "previous_stage1"
        expected.append([case.form, case.order, case.mode, prior, str(case.stages)])
    if rows != expected:
        raise ValueError("Stage labels and circuit inventory disagree")


def run(work, *cmd):
    process = subprocess.run(cmd, cwd=work, text=True, capture_output=True, check=False, timeout=90)
    if process.returncode:
        raise ValueError(f"{work.name}: {cmd[0]} failed\n{process.stdout[-800:]}\n{process.stderr[-800:]}")
    return process.stdout


def vectors(case, alphabet):
    return product(alphabet, alphabet if case.guarded else "1", alphabet)


def capture(case, src, sel, old):
    first = src if sel == "1" else "0"
    return first + (first if case.stages == 1 else old)


def replay(work, case):
    # Establish an arbitrary old stage1 with the guard open. Load sel one
    # edge early because its new value arrives only after the sampling edge.
    lines = ["""module tb;
    logic src_clk = 0, dst_clk = 0, src_i, sel_i;
    wire q;
    top dut(.*);
    task automatic drive(input logic d, g);
        src_i = d; sel_i = g;
        #1 src_clk = 1; #1 src_clk = 0;
        #1 dst_clk = 1; #1 dst_clk = 0;
    endtask
    initial begin
        drive(0, 1);"""]
    for src, sel, old in vectors(case, "01xz"):
        lines.append(f"""        drive(1'b{old}, 1'b{sel});
        $write("%b", dut.stage1);
        drive(1'b{src}, 1'b1);
        $display("%b%b", dut.stage1, q);""")
    (work / "tb.sv").write_text("\n".join(lines + ["    end", "endmodule", ""]))
    run(work, "iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv", "tb.sv")
    rows = run(work, "vvp", "sim").splitlines()
    (work / "sim").unlink()
    trace = ["src sel old observed_old observed_stage1 observed_q"]
    for (src, sel, old), row in zip(vectors(case, "01xz"), rows, strict=True):
        expected = old + capture(case, src, sel, old)
        if row != expected:
            raise ValueError(f"{case.name}: wrong capture {src} {sel} {old}: {row}, expected {expected}")
        trace.append(" ".join((src, sel, old, *row)))
    (work / "trace.txt").write_text("\n".join(trace) + "\n")
    return len(rows)


def check_pins(work, case, frontend):
    mod = json.loads((work / f"{frontend}.json").read_text())["modules"]["top"]
    wires = {name: net["bits"] for name, net in mod["netnames"].items()}
    drivers = {bit: cell for cell in mod["cells"].values()
               for key, direction in cell["port_directions"].items() if direction == "output"
               for bit in cell["connections"][key]}

    def d_pin(name, clock):
        cell = drivers[wires[name][0]]
        pins = cell["connections"]
        if (cell["type"] != "$dff" or pins["Q"] != wires[name] or pins["CLK"] != wires[clock]
                or int(cell["parameters"]["CLK_POLARITY"], 2) != 1):
            raise ValueError(f"{case.name}: wrong FF or clock on {name}")
        return pins["D"]

    if d_pin("src", "src_clk") != wires["src_i"]:
        raise ValueError(f"{case.name}: wrong launch")
    if case.guarded and d_pin("sel", "dst_clk") != wires["sel_i"]:
        raise ValueError(f"{case.name}: wrong selector")
    first = d_pin("stage1", "dst_clk")
    second = d_pin("stage2", "dst_clk")
    if first == wires["stage1"] or second != (first if case.stages == 1 else wires["stage1"]):
        raise ValueError(f"{case.name}: wrong predecessor on stage2.D")
    q = wires["q"]
    if q != wires["stage2"]:
        buf = drivers[q[0]]
        if buf["type"] != "$buf" or buf["connections"]["A"] != wires["stage2"]:
            raise ValueError(f"{case.name}: wrong output")
    opt = json.loads((work / f"{frontend}_opt.json").read_text())["modules"]["top"]["netnames"]
    if (opt["stage1"]["bits"] == opt["stage2"]["bits"]) != (case.stages == 1):
        raise ValueError(f"{case.name}: unexpected optimized FF sharing")


def synthesize(work, case, frontend):
    slang = frontend == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    script = [f"{read} top.sv", "hierarchy -top top", "proc", "check -assert",
              f"write_json {frontend}.json", f"write_rtlil {frontend}.il",
              "opt", "check -assert", f"write_json {frontend}_opt.json"]
    (work / f"{frontend}.ys").write_text("\n".join(script) + "\n")
    run(work, "yosys", "-Q", "-T", *(["-m", "slang"] if slang else []), f"{frontend}.ys")
    check_pins(work, case, frontend)

    # The same src and sel with both old values distinguish parallel copies
    # from a serial pipeline without relying on register names after opt.
    proofs = [f"read_rtlil {frontend}.il"]
    for src, sel, old in vectors(case, "01"):
        first, second = capture(case, src, sel, old)
        init = f"-set-init src {src} -set-init stage1 {old}"
        if case.guarded:
            init += f" -set-init sel {sel}"
        proofs.append(f"sat -seq 2 {init} -prove-skip 1 -prove stage1 {first} -prove q {second} -verify")
    (work / f"{frontend}_sat.ys").write_text("\n".join(proofs) + "\n")
    log = run(work, "yosys", "-Q", "-T", f"{frontend}_sat.ys")
    (work / f"{frontend}_sat.log").write_text(log)
    if log.count("SAT proof finished - no model found: SUCCESS!") != len(proofs) - 1:
        raise ValueError(f"{case.name}: incomplete transition proofs")
    return len(proofs) - 1


def induct(work, case):
    d = "sel ? src : 1'b0" if case.guarded else "src"
    previous = "newer" if case.stages == 1 else "older"
    monitor = f"""
    logic newer, older;
    logic [1:0] count = 0;
    always @(posedge dst_clk) begin
        newer <= {d};
        older <= newer;
        if (count < 2) count <= count + 1'b1;
    end
    always @* begin
        if (count >= 1) assert(stage1 == newer);
        if (count >= {case.stages}) assert(q == {previous});
    end
"""
    rtl = (work / "top.sv").read_text()
    (work / "formal.sv").write_text(rtl.replace("endmodule", monitor + "endmodule"))
    (work / "history.sby").write_text("""[options]
mode prove
multiclock on
timeout 60
[engines]
abc pdr
[script]
read_verilog -formal -sv formal.sv
prep -top top
[files]
formal.sv
""")
    log = run(work, "sby", "-f", "history.sby")
    (work / "proof.log").write_text(log)
    if "DONE (PASS, rc=0)" not in log:
        raise ValueError(f"{case.name}: missing history proof")


def verify(out):
    suite = list(cases())
    labels(suite)
    counts = Counter()
    for case in suite:
        work = out / case.name
        work.mkdir(parents=True, exist_ok=True)
        (work / "top.sv").write_text(case.rtl)
        counts["rtl_vectors"] += replay(work, case)
        for frontend in ("native", "slang"):
            counts[frontend + "_sat"] += synthesize(work, case, frontend)
            counts["pin_checks"] += 1
        induct(work, case)
        counts["pdr"] += 1
    return dict(counts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Preserve RTL, traces, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
