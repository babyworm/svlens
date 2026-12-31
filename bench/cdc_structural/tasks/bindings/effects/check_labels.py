"""Check ordered samples, contrast mutations and observe ambiguous calls."""

import argparse
import csv
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bindings.actuals.check_labels import fixtures, verify
from bench.cdc_structural.tasks.bindings.boundaries.check_stages import STAGES
from bench.cdc_structural.tasks.bindings.effects.designs import (
    control_designs,
    designs,
    order_probes,
)
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate, yosys


def cases(family=None):
    """Only deterministic designs enter the scored population."""
    for case in fixtures(HERE / "labels.csv", dict(designs())):
        if family is None or case.family == family:
            yield case


def controls():
    yield from fixtures(HERE / "controls.csv", dict(control_designs()))


def check_contrasts(ordered, changes):
    with (HERE / "controls.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            original = ordered[row["contrast"]]
            changed = changes[row["name"]]
            for state, bits in original.items():
                changed_output = bits != changed[state]
                if changed_output != (state[0] != state[1]):
                    raise ValueError(f"{row['name']}: wrong contrast with {row['contrast']} at {state}")


def observe_order(probe, ordered, tmp, sat):
    """Classify observed inputs against both schedules without creating pair labels."""
    left, right = probe.schedules
    states = list(ordered[left])
    binary = [s for s in states if set(s) <= {"0", "1"}]
    if not any(ordered[left][s] != ordered[right][s] for s in binary):
        raise ValueError(f"{probe.name}: schedules cannot be distinguished")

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
    (tmp / "top.sv").write_text(probe.rtl)
    models = {"rtl": "top.sv"}
    if sat:
        commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "design -save raw"]
        for stage, command in STAGES.items():
            models[stage] = f"{stage}.sv"
            commands.extend(
                ["design -load raw", command, "check -assert", f"write_verilog -noattr {stage}.sv"]
            )
        yosys(tmp, "; ".join(commands))

    seen = {}
    for stage, filename in models.items():
        actual = dict(zip(states, simulate(tmp, filename, bench), strict=True))
        matches = {s: {k for k in probe.schedules if actual[s] == ordered[k][s]} for s in states}
        for s in binary:
            if not matches[s]:
                raise ValueError(f"{probe.name} {stage} {s}: neither explicit schedule produced {actual[s]}")
        seen[stage] = {
            "binary_matches": sorted(set.intersection(*(matches[s] for s in binary))),
            "inputs": actual,
            "outside_on_xz": [s for s in states if not matches[s]],
        }
    return seen


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sat", action="store_true", help="also run SAT, trace pins and replay netlists")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        samples = verify("Ordered", cases(), {}, root, args.sat)
        mutations = verify("Controls", controls(), {}, root, args.sat)
        check_contrasts(samples, mutations)
        for probe in order_probes():
            for stage, result in observe_order(probe, samples, root, args.sat).items():
                print(
                    probe.name,
                    stage,
                    result["binary_matches"] or "varies by input",
                    "01 ->",
                    result["inputs"]["01"],
                    "outside on X/Z",
                    result["outside_on_xz"],
                )
