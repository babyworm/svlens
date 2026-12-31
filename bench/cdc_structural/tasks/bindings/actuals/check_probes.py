"""Check two call shapes that have no portable three-stage pair oracle."""

import subprocess
from dataclasses import replace

from bench.cdc_structural.tasks.bindings.actuals.designs import (
    order_probe,
    return_probe,
)
from bench.cdc_structural.tasks.bounded.check_labels import check_sat, replay
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate, yosys


def check_order(tables, tmp, sat):
    # A duplicate evaluation must be observable. A reordered read changes
    # the low receiver exactly when the two known inputs differ.
    schedules = ("store_first", "read_first")
    for state in ("00", "01", "10", "11"):
        if tables["evaluate_once"][state] == tables["evaluate_twice"][state]:
            raise ValueError(f"Duplicate evaluation was invisible at {state}")
        same = tables["store_first"][state] == tables["read_first"][state]
        if same != (state[0] == state[1]):
            raise ValueError(f"Invalid schedule control at {state}")

    states = list(tables["store_first"])
    steps = "\n".join(
        f"{{p_i,t_i}}=2'b{state}; #1 src_clk=1; #1 src_clk=0; #1 dst_clk=1; #1 dst_clk=0; "
        '$display("%b%b", dut.q, dut.snapshot);'
        for state in states
    )
    bench = f"""
module tb;
    logic src_clk=0, dst_clk=0, p_i, t_i;
    top dut(.src_clk, .dst_clk, .p_i, .t_i);
    initial begin
        {steps}
    end
endmodule
"""
    (tmp / "top.sv").write_text(order_probe())
    models = ["top.sv"]
    if sat:
        yosys(
            tmp,
            "read_verilog -sv top.sv; hierarchy -check -top top; proc; check -assert; "
            "write_verilog -noattr schedule.sv",
        )
        models.append("schedule.sv")
    for model in models:
        matches = set(schedules)
        for state, output in zip(states, simulate(tmp, model, bench), strict=True):
            if model != "top.sv" and set(state) - {"0", "1"}:
                continue
            allowed = {name for name in schedules if tables[name][state] == output}
            if not allowed:
                raise ValueError(f"{model} {state}: neither explicit schedule produced {output}")
            matches &= allowed
        print("Observed argument order", model, sorted(matches) or "varies by input")


def check_return(twin, expected, tmp, sat):
    # An assignment to the result provides an independently checked
    # counterpart even on frontends without a return-statement parser.
    case = replace(twin, name="return_statement", rtl=return_probe())
    if replay(case, tmp) != expected:
        raise ValueError("Explicit return and assignment to the function result disagree")
    if not sat:
        return
    (tmp / "top.sv").write_text(case.rtl)
    parsed = subprocess.run(
        ["yosys", "-q", "-p", "read_verilog -sv top.sv"],
        cwd=tmp,
        capture_output=True,
        text=True,
        timeout=15,
        check=False,
    )
    if parsed.returncode:
        (line,) = [i for i, text in enumerate(case.rtl.splitlines(), 1) if "return a;" in text]
        if f"top.sv:{line}: ERROR: syntax error" not in parsed.stderr:
            raise ValueError(f"Unexpected return-statement failure: {parsed.stderr}")
        print("Explicit return passed Icarus. This Yosys frontend rejected the return statement.")
    else:
        check_sat(case, expected, tmp)
        print("Explicit return passed Icarus and four Yosys SAT checks.")
