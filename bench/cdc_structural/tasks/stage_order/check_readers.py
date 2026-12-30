"""Replay reader labels independently of the analysis graph."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .check_labels import run
    from .readers import cases
else:
    from check_labels import run
    from readers import cases


def replay(work, suite, simulator):
    # Change the launch value between the two receiving edges. A
    # zero-delay bypass and an extra register both fail this test.
    modules = []
    signals = []
    checks = []
    for case in suite:
        modules.append(case.rtl.replace("module top(", f"module {case.name}("))
        port = "d" if case.width == 4 else "d[0]"
        signals.append(f"    wire [3:0] {case.name}_z; {case.name} u_{case.name}"
                       f"(clk_a, clk_b, {port}, {case.name}_z);")
        expected = ", ".join("1'b0" if p is None else f"v[{p}]" for p in reversed(case.pins))
        checks.append(f"            if ({case.name}_z !== {{{expected}}}) $fatal(1, \"{case.name} v=%b\",v);")
    tb = """module tb;
    bit clk_a, clk_b;
    logic [3:0] d, v;
SIGNALS
    initial begin
        for (integer i = 0; i < 16; i++) begin
            v = i[3:0]; d = v;
            #1 clk_a=1; #1 clk_a=0;
            #1 clk_b=1; #1 clk_b=0;
            d = ~v;
            #1 clk_a=1; #1 clk_a=0;
            #1 clk_b=1; #1 clk_b=0;
CHECKS
        end
        $display("All vectors passed");
        $finish;
    end
endmodule
"""
    tb = tb.replace("SIGNALS", "\n".join(signals)).replace("CHECKS", "\n".join(checks))
    (work / "tb.sv").write_text("\n".join(modules) + tb)
    if simulator == "verilator":
        run(work, "verilator", "--binary", "--timing", "--top", "tb", "-j", "2", "tb.sv")
        result = run(work, "obj_dir/Vtb")
    else:
        run(work, "iverilog", "-g2012", "-s", "tb", "-o", "sim", "tb.sv")
        result = run(work, "vvp", "sim")
    if "All vectors passed" not in result:
        raise ValueError("Incomplete replay")


def check_pins(work, case, frontend):
    # The optimizer can merge identical FFs. Inspect the RTL D pins before opt.
    (work / "top.sv").write_text(case.rtl)
    reader = "read_verilog -sv" if frontend == "native" else "read_slang"
    plugin = [] if frontend == "native" else ["-m", "slang"]
    run(work, "yosys", *plugin, "-q", "-p", f"{reader} top.sv; proc; write_json {frontend}.json")
    module = json.loads((work / f"{frontend}.json").read_text())["modules"]["top"]
    nets = {k: v["bits"] for k, v in module["netnames"].items()}
    flops = {tuple(p["Q"]): p for cell in module["cells"].values()
             if cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2) == 1
             for p in (cell["connections"],)}
    for ff, clk, data in (("a", "clk_a", nets["d"]), ("s", "clk_b", nets["a"]),
                          ("z", "clk_b", ["0" if p is None else nets["s"][p] for p in case.pins])):
        pins = flops[tuple(nets[ff])]
        if pins["CLK"] != nets[clk] or pins["D"] != data:
            raise ValueError(f"{frontend} {case.name}: unexpected D or clock at {ff}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path)
    parser.add_argument("--refs", action="store_true", help="also replay ref arguments in a capable simulator")
    parser.add_argument("--simulator", choices=("iverilog", "verilator"), default="iverilog")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        work = args.save or Path(tmp)
        work.mkdir(parents=True, exist_ok=True)
        suite = [c for c in cases() if args.refs or c.form != "ref"]
        replay(work, suite, args.simulator)
        checked = 0
        for case in suite:
            if case.form == "ref":
                continue
            out = work / case.name
            out.mkdir(exist_ok=True)
            for frontend in ("native", "slang"):
                check_pins(out, case, frontend)
                checked += 1
        print(f"{len(suite)} readers, {16 * len(suite)} RTL captures, {checked} netlists")


if __name__ == "__main__":
    main()
