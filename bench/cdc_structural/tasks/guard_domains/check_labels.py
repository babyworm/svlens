"""Check edge-specific selection in RTL and clock pins in two Yosys readers."""

import argparse
import csv
import json
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .designs import Sample, cases
else:
    from designs import Sample, cases

from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import run


def labels(suite):
    with Path(__file__).with_name("labels.csv").open() as stream:
        rows = list(csv.reader(stream))
    expected = [["site", "domain", "selector_clock", "selector_edge",
                 "selector_width", "pass_if", "else_value", "stages"]]
    for c in suite:
        expected.append([c.site, c.domain, c.selector_clock, c.selector_edge,
                         str(c.width), "1" if c.width == 1 else "00", "0", str(c.stages)])
    if rows != expected:
        raise ValueError("Selector labels and circuit inventory disagree")


def pins(work, case, frontend):
    slang = frontend == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    script = f"{read} top.sv; hierarchy -top top; proc; check -assert; write_json {frontend}.json"
    run(work, "yosys", "-Q", "-T", *(["-m", "slang"] if slang else []), "-p", script)
    mod = json.loads((work / f"{frontend}.json").read_text())["modules"]["top"]
    wires = {name: net["bits"] for name, net in mod["netnames"].items()}
    drivers = {bit: cell for cell in mod["cells"].values()
               for port, direction in cell["port_directions"].items() if direction == "output"
               for bit in cell["connections"][port]}

    def d_pin(signal, clock, edge="posedge"):
        ff = drivers[wires[signal][0]]
        conn = ff["connections"]
        if (ff["type"] != "$dff" or conn["Q"] != wires[signal] or conn["CLK"] != wires[clock]
                or int(ff["parameters"]["CLK_POLARITY"], 2) != int(edge == "posedge")):
            raise ValueError(f"{case.name}: wrong FF or clock on {signal}")
        return conn["D"]

    selector_d = d_pin("sel", case.selector_clock, case.selector_edge)
    if d_pin("src", "src_clk") != wires["src_i"] or selector_d != wires["sel_i"]:
        raise ValueError(f"{case.name}: wrong data or selector launch")
    mux = drivers[d_pin("stage1", "dst_clk")[0]]
    conn = mux["connections"]
    if mux["type"] != "$mux" or conn["B"] != wires["src"] or conn["A"] != ["0"]:
        raise ValueError(f"{case.name}: wrong mux inputs")
    select = conn["S"]
    if case.width == 2:
        test = drivers[select[0]]
        if test["type"] != "$logic_not":
            raise ValueError(f"{case.name}: expected a zero test")
        select = test["connections"]["A"]
    if case.via_wire:
        if select != wires["enable"]:
            raise ValueError(f"{case.name}: selector bypassed its alias")
        for src in ("tap", "sel"):
            if select != wires[src]:
                buf = drivers[select[0]]
                if buf["type"] != "$buf" or buf["connections"] != {"A": wires[src], "Y": select}:
                    raise ValueError(f"{case.name}: wrong selector alias")
            select = wires[src]
    if len(select) != case.width or select != wires["sel"]:
        raise ValueError(f"{case.name}: wrong mux selector")
    if d_pin("stage2", "dst_clk") != wires["stage1"]:
        raise ValueError(f"{case.name}: wrong stage2 input")
    if wires["q"] != wires["stage2"]:
        buf = drivers[wires["q"][0]]
        if buf["type"] != "$buf" or buf["connections"]["A"] != wires["stage2"]:
            raise ValueError(f"{case.name}: wrong output")


def replay(work, case):
    # Vary sel_i independently at each candidate edge.
    tb = f"""module tb;
    localparam W = {case.width};
    logic src_clk = 0, dst_clk = 0, ctrl_clk = 0, src_i;
    logic [W-1:0] sel_i, rise, fall, ctrl;
    wire q;
    top dut(.*);
    initial begin
        for (integer i = 0; i < (1 << (1+3*W)); i++) begin
            {{src_i, rise, fall, ctrl}} = i[3*W:0];
            #1 src_clk = 1; #1 src_clk = 0;
            #1 sel_i = rise;  #1 dst_clk = 1;
            #1 sel_i = fall;  #1 dst_clk = 0;
            #1 sel_i = ctrl;  #1 ctrl_clk = 1;
            #1 sel_i = ~ctrl; #1 ctrl_clk = 0;
            #1 $write("%b ", dut.sel);
            #1 dst_clk = 1; #1 dst_clk = 0; #1 $write("%b ", dut.stage1);
            #1 dst_clk = 1; #1 $display("%b", q); dst_clk = 0;
        end
    end
endmodule
"""
    (work / "tb.sv").write_text(tb)
    run(work, "iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv", "tb.sv")
    rows = run(work, "vvp", "sim").splitlines()
    (work / "sim").unlink()
    values = range(1 << case.width)
    vectors = product("01", values, values, values)
    trace = ["src rise fall ctrl observed_sel stage1 q"]
    for (src, rise, fall, ctrl), row in zip(vectors, rows, strict=True):
        sel = {"dst_pos": rise, "dst_neg": fall, "ctrl_pos": ctrl}[case.domain]
        data = src if sel == (1 if case.width == 1 else 0) else "0"
        expected = f"{sel:0{case.width}b} {data} {data}"
        if row != expected:
            raise ValueError(f"{case.name}: wrong capture {src} {rise} {fall} {ctrl}: {row}, expected {expected}")
        trace.append(f"{src} {rise} {fall} {ctrl} {row}")
    (work / "trace.txt").write_text("\n".join(trace) + "\n")
    return len(rows)


def verify(out):
    suite = list(cases())
    labels(suite)
    suite += [Sample(c.site, c.domain, True) for c in suite]
    vectors = checks = 0
    for case in suite:
        work = out / case.name
        work.mkdir(parents=True, exist_ok=True)
        (work / "top.sv").write_text(case.rtl)
        vectors += replay(work, case)
        for frontend in ("native", "slang"):
            pins(work, case, frontend)
            checks += 1
    return {"circuits": len(suite), "rtl_vectors": vectors, "pin_checks": checks}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, edge traces and netlists")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
