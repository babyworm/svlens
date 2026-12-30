"""Check selector arrival orders in the actual D cone of the receiving FF."""

import argparse
import csv
import json
import sys
from collections import Counter, defaultdict
from itertools import permutations
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[5]))
from bench.cdc_structural.tasks.bindings.boundaries.check_labels import cases
from bench.cdc_structural.tasks.bindings.check_labels import Task
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import (
    endpoints,
    lower,
    simulate,
    yosys,
)

STAGES = ("noopt", "proc", "opt", "synth")


def designs():
    for case in cases():
        if case.roles["q"]["t"] == "absent" and case.stage_roles["noopt"]["q"]["t"] == "control":
            yield case.name, case.rtl
    # Independent copies of t can create a binary pulse in these two controls.
    yield "gap", Task("q <= (r & l) | (r & ~l);", guard="l").render()
    yield "overlap", Task("q <= (r | l) & (r | ~l);", guard="l").render()


def split(net):
    """Replace only t's first fanout pins on paths to q.D. Stop at other FFs."""
    mod, drivers, launches, receiver = endpoints(net, "q")
    cells = mod["cells"]
    if "SRST" in receiver or "R" in receiver:
        raise ValueError("The receiver must have no extra load control")
    root, = receiver["D"]
    if launches.get(root) == "t":
        raise ValueError("Unconditional selector transfer")
    # The default arm for an unassigned automatic local may be an X-fed FF.
    undefined = {c["connections"]["Q"][0] for c in cells.values()
                 if c["type"] == "$dff" and c["connections"]["D"] == ["x"]
                 and c["connections"]["CLK"] == receiver.get("CLK")}
    stack, visited, cuts, pmuxes = [root], set(), [], []
    while stack:
        wire = stack.pop()
        if wire in ("0", "1", "x") or wire in launches or wire in undefined:
            continue
        name = drivers[wire]
        if name in visited:
            continue
        visited.add(name)
        cell = cells[name]
        if cell["type"] == "$pmux":
            pmuxes.append(cell["connections"]["S"])
        for pin, bits in cell["connections"].items():
            if cell["port_directions"][pin] == "input":
                for i, value in enumerate(bits):
                    if launches.get(value) == "t":
                        cuts.append((name, pin, i))
                    else:
                        stack.append(value)
    if len(cuts) > 2 or any(len(bus) != 2 for bus in pmuxes) or len(pmuxes) > 1:
        raise ValueError("Unexpected selector fanout or parallel mux width")
    buses = [n["bits"] for group in ("netnames", "ports") for n in mod[group].values()]
    buses.extend(b for cell in cells.values() for b in cell["connections"].values())
    next_id = 1 + max(bit for bus in buses for bit in bus if isinstance(bit, int))
    for i, (name, pin, j) in enumerate(cuts):
        cells[name]["connections"][pin][j] = next_id + i
    for name, direction, bits in (
        ("arrival", "input", [next_id, next_id + 1]),
        ("sample", "output", [root]),
        ("selects", "output", pmuxes[0] if pmuxes else ["0", "0"]),
    ):
        mod["ports"][name] = {"direction": direction, "bits": bits}
        mod["netnames"][name] = {"hide_name": 0, "bits": bits, "attributes": {}}
    return cuts


BENCH = """module tb;
    logic src_clk=0, dst_clk=0, p_i=0, t_i=0;
    logic [1:0] arrival;
    wire sample;
    wire [1:0] selects;
    top dut(.src_clk, .dst_clk, .p_i, .t_i, .arrival, .sample, .selects);
    initial for (int i=0; i<8; ++i) begin
        {p_i,arrival}=i[2:0]; t_i=arrival[0];
        #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        #1 $display("%b %b", sample, selects);
    end
endmodule
"""


def check(folder, label, stage, net, totals):
    cuts = split(net)
    n = len(cuts)
    if n != int(label[stage]):
        raise ValueError(f"{label['case']}/{stage}: expected {label[stage]} selector pins, got {cuts}")
    (folder / "split.json").write_text(json.dumps(net))
    yosys(folder, "read_json split.json; hierarchy -check -top top; check -assert; write_verilog -noattr split.sv")
    table = [s.split() for s in simulate(folder, "split.sv", BENCH)]
    if len(table) != 8 or any(len(row) != 2 or row[0] not in ("0", "1", "x")
                                or row[1] not in ("00", "01", "10", "11") for row in table):
        raise ValueError("Incomplete split replay")
    outcomes = defaultdict(set)
    witnesses = []
    for fixed in (0, 1):
        settled = str(fixed ^ int(label["invert"]))
        for start in (0, 3):
            for order in permutations(range(n)):
                index = fixed * 4 + start
                path = [table[index]]
                for pin in order:
                    index ^= 1 << pin
                    path.append(table[index])
                if any(v != settled or bus == "11" for v, bus in (path[0], path[-1])):
                    raise ValueError(f"Wrong settled value at p={fixed}: {path}")
                for value, bus in path[1:-1]:
                    if bus == "11":
                        kind = "overlap"
                    elif value == "x":
                        kind = "unknown"
                    elif value != settled:
                        kind = "pulse"
                    else:
                        continue
                    outcomes[kind].add(str(fixed))
                    witnesses.append((fixed, start, order, kind, path))
                totals["orders"] += 1
    for key in ("pulse", "unknown", "overlap"):
        expected = label[key] if n == 2 else ""
        if set(expected) != outcomes[key]:
            raise ValueError(f"{label['case']}/{stage}: {key} expected {expected}, got {witnesses}")
        totals[f"{stage}_{key}"] += bool(expected)
    (folder / "arrivals.json").write_text(json.dumps({"cuts": cuts, "table": table, "witnesses": witnesses}, indent=2))


def verify(output):
    if output.exists() and any(output.iterdir()):
        raise ValueError(f"Choose an empty output directory: {output}")
    totals = Counter()
    circuits = dict(designs())
    with (HERE / "labels.csv").open() as stream:
        for label in csv.DictReader(stream):
            name = label["case"]
            folder = output / name
            folder.mkdir(parents=True)
            designs_by_stage = lower(circuits.pop(name), folder, full=True)
            for stage in STAGES:
                root = folder / stage
                root.mkdir(exist_ok=True)
                check(root, label, stage, designs_by_stage[stage], totals)
            totals["circuits"] += 1
    if circuits:
        raise ValueError(f"Missing reference: {list(circuits)}")
    return totals


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--save", type=Path, help="keep RTL, synthesized cones and per-order traces")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
