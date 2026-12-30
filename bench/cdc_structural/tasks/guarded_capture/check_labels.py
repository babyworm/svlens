"""Check first-stage data, lowered FF pins and the only user of stage1."""

import argparse
import csv
import json
import sys
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .designs import Sample, cases
else:
    from designs import Sample, cases

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import run

HERE = Path(__file__).resolve().parent


def labels(suite):
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.reader(stream))
    expected = [["case", "selector_clock", "selector_width", "pass_if", "else_value", "stages"]]
    for case in suite:
        expected.append([case.site, case.selector_clock, str(case.width), "00" if case.width == 2 else "1",
                         "other" if "other" in case.roles else "0", str(case.stages)])
    if rows != expected:
        raise ValueError("Labels and generated circuit inventory disagree")


def check_pins(path, case, original=None):
    """Check named clock pins separately because SAT steps all FFs together."""
    mod = json.loads(path.read_text())["modules"]["task_branch_outputs" if original else "top"]
    wires = {name: info["bits"] for name, info in mod["netnames"].items()}
    if original:
        source, suffix, bit = original
        wires.update(src=wires[source], src_i=wires["d"], src_clk=wires["clk_" + source],
                     dst_clk=wires["clk_b"], sel=wires["k_b" if case.width == 2 else "en_b"],
                     sel_i=wires["kd" if case.width == 2 else "d"], stage1=wires["s1_" + suffix],
                     stage2=wires["s2_" + suffix], q=[wires["o"][bit]])
    cells = mod["cells"]
    drivers = {wire: name for name, cell in cells.items()
               for pin, direction in cell["port_directions"].items() if direction == "output"
               for wire in cell["connections"][pin]}

    def driver(bits, kind):
        cell = cells.get(drivers.get(bits[0]))
        if not cell or cell["type"] != kind:
            raise ValueError(f"{path}: expected {kind} at {bits}")
        return cell

    def dff(signal, clock):
        cell = driver(wires[signal], "$dff")
        pins = cell["connections"]
        if (pins["Q"] != wires[signal] or pins["CLK"] != wires[clock]
                or int(cell["parameters"]["CLK_POLARITY"], 2) != 1):
            raise ValueError(f"{path}: unexpected FF or clock at {signal}")
        return pins["D"]

    clocks = {"src": "src_clk", "other": "ctrl_clk", "sel": case.selector_clock}
    for signal in case.roles:
        if dff(signal, clocks[signal]) != wires[signal + "_i"]:
            raise ValueError(f"{path}: wrong launch at {signal}")
    first = dff("stage1", "dst_clk")
    mux = driver(first, "$mux")["connections"]
    selector = mux["S"] if case.width == 1 else driver(mux["S"], "$logic_not")["connections"]["A"]
    if (selector != wires["sel"] or mux["B"] != wires["src"]
            or mux["A"] != (wires["other"] if "other" in case.roles else ["0"])):
        raise ValueError(f"{path}: wrong first-stage pins")
    if case.stages == 2:
        if dff("stage2", "dst_clk") != wires["stage1"]:
            raise ValueError(f"{path}: second stage does not copy the first")
        readers = [(name, pin) for name, cell in cells.items()
                   for pin, direction in cell["port_directions"].items() if direction == "input"
                   and wires["stage1"][0] in cell["connections"][pin]]
        if readers != [(drivers[wires["stage2"][0]], "D")]:
            raise ValueError(f"{path}: extra first-stage loads {readers}")
    output = wires["q"]
    if output != wires[f"stage{case.stages}"]:
        pins = driver(output, "$buf")["connections"]
        output = [pins["A"][pins["Y"].index(output[0])]]
    if output != wires[f"stage{case.stages}"]:
        raise ValueError(f"{path}: wrong visible output")


def original_pins(work, frontend):
    top = "task_branch_outputs"
    (work / (top + ".sv")).write_bytes((ROOT / "tests/cdc/basic" / (top + ".sv")).read_bytes())
    read = f"read_slang --top {top}" if frontend == "slang" else "read_verilog -sv"
    plugin = ["-m", "slang"] if frontend == "slang" else []
    script = (f"{read} {top}.sv; hierarchy -top {top}; proc; check -assert; write_json {frontend}.json")
    run(work, "yosys", "-Q", "-T", *plugin, "-p", script)
    sites = {"task_if": ("a3", "en", 4), "task_case": ("a4", "case", 3), "task_local": ("a6", "local", 1)}
    for site, original in sites.items():
        check_pins(work / f"{frontend}.json", Sample(site), original)
    return len(sites)


def synthesize(work, case, frontend):
    slang = frontend == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    script = [f"{read} top.sv", "hierarchy -top top", "proc", "check -assert",
              f"write_json {frontend}.json", f"write_verilog -noattr {frontend}.sv"]
    vectors = list(case.vectors("01"))
    for src, sel, other in vectors:
        init = f"-set-init src {src} -set-init sel {int(sel, 2)}"
        if "other" in case.roles:
            init += f" -set-init other {other}"
        value = case.expected(src, sel, other)
        script.append(f"sat -seq 2 {init} -prove-skip 1 -prove stage1 {value} -verify")
        if case.stages == 2:
            script.append(f"sat -seq 3 {init} -prove-skip 2 -prove q {value} -verify")
    (work / f"{frontend}.ys").write_text("\n".join(script) + "\n")
    log = run(work, "yosys", "-Q", "-T", *(["-m", "slang"] if slang else []), f"{frontend}.ys")
    (work / f"{frontend}.log").write_text(log)
    checks = len(vectors) * case.stages
    if log.count("SAT proof finished - no model found: SUCCESS!") != checks:
        raise ValueError(f"{work.name}: missing proofs")
    check_pins(work / f"{frontend}.json", case)
    return checks


def replay(work, case, design, rtl=None):
    lines = [
        """module tb;
    logic src_clk = 0, dst_clk = 0, ctrl_clk = 0, src_i, other_i;
    logic""" + (" [1:0]" if case.width == 2 else "") + """ sel_i;
    wire q;
    top dut(.*);
    initial begin"""
    ]
    vectors = list(case.vectors("01xz"))
    for src, sel, other in vectors:
        lines.append(f"""        src_i = 1'b{src}; sel_i = {case.width}'b{sel}; other_i = 1'b{other};
        #1 src_clk = 1; #1 src_clk = 0; #1 ctrl_clk = 1; #1 ctrl_clk = 0;
        repeat (2) begin #1 dst_clk = 1; #1 dst_clk = 0; end
        #1 $write("%b", dut.stage1);
        #1 dst_clk = 1; #1 dst_clk = 0; #1 $display("%b", q);""")
    (work / "tb.sv").write_text("\n".join(lines + ["    end", "endmodule", ""]))
    run(work, "iverilog", "-g2012", "-s", "tb", "-o", "sim", design + ".sv", "tb.sv")
    rows = run(work, "vvp", "sim").splitlines()
    (work / "sim").unlink()
    trace = []
    for i, (vector, value) in enumerate(zip(vectors, rows, strict=True)):
        src, sel, other = vector
        # Icarus 12 retains Z, 14 produces X here. Record the observed choice.
        if rtl is None and src == other == "z" and sel in ("x", "z"):
            if value not in ("xx", "zz"):
                raise ValueError(f"{work.name}: unrecognized unknown merge {vector}: {value}")
            expected = "xx|zz"
        else:
            expected = case.expected(*vector) * 2 if rtl is None else rtl[i]
            binary = not (set("".join(vector)) & set("xz"))
            if value != expected and (rtl is None or binary):
                raise ValueError(f"{work.name}: {design} {vector}: {value}, expected {expected}")
        trace.append(" ".join((*vector, value, expected)))
    (work / f"{design}.txt").write_text("\n".join(trace) + "\n")
    return rows


def verify(out):
    suite = list(cases())
    labels(suite)
    counts = Counter()
    out.mkdir(parents=True, exist_ok=True)
    for frontend in ("native", "slang"):
        counts["original_pin_checks"] += original_pins(out, frontend)
    for case in suite:
        work = out / case.name
        work.mkdir(parents=True, exist_ok=True)
        (work / "top.sv").write_text(case.rtl)
        rtl = replay(work, case, "top")
        counts["rtl_vectors"] += len(rtl)
        for (src, sel, other), value in zip(case.vectors("01xz"), rtl, strict=True):
            if src == other == "z" and sel in ("x", "z"):
                counts["unknown_z_merge_" + value] += 1
        for frontend in ("native", "slang"):
            counts["sat"] += synthesize(work, case, frontend)
            counts["pin_checks"] += 1
            rows = replay(work, case, frontend, rtl)
            counts[frontend + "_vectors"] += len(rows)
            counts[frontend + "_xz_differences"] += sum(a != b for a, b in zip(rows, rtl, strict=True))
    return dict(counts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep stimuli, traces, Yosys netlists and proofs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
