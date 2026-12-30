"""Check unequal first-load arrivals at the snapshot FF in the 19 parent circuits."""

import argparse
import csv
import json
import re
import sys
from collections import Counter, defaultdict
from itertools import pairwise, permutations, product
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[6]))
from bench.cdc_structural.tasks.bindings.branch_effects import (
    check_dynamic_index as indexed,
)
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.designs import cases
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import (
    lower,
    simulate,
    yosys,
)

STAGES = ("noopt", "proc", "opt", "noabc", "synth")
BINARY = tuple(map("".join, product("01", repeat=6)))


def split(net, case):
    """Cut each immediate launch load in the snapshot D cone, once per input pin."""
    mod = net["modules"]["top"]
    cells = mod["cells"]
    drivers = {}
    for name, cell in cells.items():
        for port, wires in cell["connections"].items():
            if cell["port_directions"][port] == "output":
                for lane, wire in enumerate(wires):
                    if wire in drivers:
                        raise ValueError(f"Multiple drivers on bit {wire}")
                    drivers[wire] = name, port, lane

    def flop(signal, clock):
        wire, = mod["ports"][signal]["bits"]
        name, port, lane = drivers[wire]
        cell = cells[name]
        pins = cell["connections"]
        if cell["type"] not in ("$dff", "$_DFF_P_") or port != "Q" or set(pins) - {"Q", "D", "C", "CLK"}:
            raise ValueError(f"Unsupported FF or load control at {signal}")
        if (pins.get("CLK", pins.get("C")) != mod["ports"][clock]["bits"]
                or int(cell["parameters"].get("CLK_POLARITY", "1"), 2) != 1):
            raise ValueError(f"Wrong clock at {signal}")
        return name, lane, pins["D"][lane]

    sources = {}
    for src in case.sources:
        if [flop(src, "src_clk")[2]] != mod["ports"][src + "_i"]["bits"]:
            raise ValueError(f"Wrong launch data at {src}")
        sources[mod["ports"][src]["bits"][0]] = src
    receiver, bit, _ = flop("snapshot", "dst_clk")
    cuts, seen = {}, set()

    def walk(cell_name, pin, lane):
        wire = cells[cell_name]["connections"][pin][lane]
        if wire in sources:
            cuts[cell_name, pin, lane] = sources[wire]
            return
        if wire in ("0", "1") or wire in seen:
            return
        seen.add(wire)
        name, output, pos = drivers[wire]
        cell = cells[name]
        kind = cell["type"]
        if output != "Y" or kind == "$pmux":
            raise ValueError(f"Unexpected cell in snapshot cone: {kind}")
        for port, wires in cell["connections"].items():
            if cell["port_directions"][port] != "input":
                continue
            # Follow the observed lane, including the carry prefix of a negation.
            if kind in ("$and", "$or", "$not", "$mux") and port != "S":
                walk(name, port, pos)
            else:
                width = min(pos + 1, len(wires)) if kind == "$neg" else len(wires)
                for i in range(width):
                    walk(name, port, i)

    walk(receiver, "D", bit)
    buses = [n["bits"] for key in ("netnames", "ports") for n in mod[key].values()]
    buses.extend(bits for cell in cells.values() for bits in cell["connections"].values())
    first = 1 + max(wire for bus in buses for wire in bus if isinstance(wire, int))
    for i, (name, port, lane) in enumerate(cuts):
        cells[name]["connections"][port][lane] = first + i
    # Optimization can merge snapshot and q. Their shared D may be a direct load.
    root = cells[receiver]["connections"]["D"][bit]
    for name, direction, bits in (
        ("arrive", "input", list(range(first, first + len(cuts)))),
        ("sample", "output", [root]),
    ):
        mod["ports"][name] = {"direction": direction, "bits": bits}
        mod["netnames"][name] = {"hide_name": 0, "bits": bits, "attributes": {}}
    return cuts


def truth_table(folder, net, width):
    (folder / "split.json").write_text(json.dumps(net))
    # Split vector operators after cutting. Otherwise eval asks for unrelated
    # FF bits feeding lanes outside the cone.
    log = yosys(folder, "read_json split.json; hierarchy -check -top top; check -assert; "
                "simplemap t:$and t:$or t:$not t:$mux; eval -table arrive -show sample; "
                "write_verilog -noattr split.sv")
    rows = re.findall(r"\d+'([01]+)\s*\|\s*1'([01])", log)
    values = {int(mask, 2): int(value) for mask, value in rows}
    if len(rows) != 1 << width or set(values) != set(range(1 << width)):
        raise ValueError(f"{folder}: incomplete or nonbinary Yosys table")
    bench = f"""module tb;
    logic [{width - 1}:0] arrive;
    wire sample;
    top dut(.arrive, .sample);
    initial for (int i=0; i<{1 << width}; ++i) begin
        arrive = i[{width - 1}:0];
        #1 $display("%b", sample);
    end
endmodule
"""
    table = [values[i] for i in range(1 << width)]
    if simulate(folder, "split.sv", bench) != list(map(str, table)):
        raise ValueError(f"{folder}: Icarus and Yosys disagree")
    return table


def measure(case, pins, table):
    if len(table) != 1 << len(pins) or set(table) - {0, 1}:
        raise ValueError(f"{case.name}: incomplete binary pin table")
    groups = defaultdict(list)
    for i, source in enumerate(pins):
        groups[source].append(i)
    masks = {s: sum(1 << i for i in groups[s]) for s in case.sources}
    absent = {s for s, role in case.pin_roles["snapshot"].items() if role == "absent"}
    static, dynamic, orders = Counter(), Counter(), Counter()
    witnesses = {}
    conditions = set()
    zero_controls = high_pulses = 0
    for bits in BINARY:
        fixed = dict(zip(case.sources, bits, strict=True))
        start = sum(masks[s] for s, value in fixed.items() if value == "1")
        if table[start] != int(case.expected(*bits)[1]):
            raise ValueError(f"{case.name}: wrong settled value at {bits}")
        for source, loads in groups.items():
            if len(loads) < 2:
                continue
            # Both transitions are included because every starting vector is used.
            for order in permutations(loads):
                states = [start]
                for i in order:
                    states.append(states[-1] ^ (1 << i))
                path = "".join(str(table[k]) for k in states)
                orders[source] += 1
                if source == "p" and fixed["d"] == fixed["u"] == "0":
                    zero_controls += 1
                    if "1" in path:
                        raise ValueError(f"{case.name}: pulse with both data inputs zero")
                if sum(a != b for a, b in pairwise(path)) < 2:
                    continue
                same = path[0] == path[-1]
                kind, counts = ("static", static) if same else ("dynamic", dynamic)
                counts[source] += 1
                trace = {"inputs": bits, "moving": source, "order": order, "masks": states, "D": path}
                witnesses.setdefault(f"{kind}_{source}", trace)
                if source != "p" or not same:
                    continue
                high_pulses += fixed["d"] == fixed["u"] == "1"
                for held in sorted(absent - {"p"}):
                    other = "".join(str(table[k ^ masks[held]]) for k in states)
                    if other[0] != path[0] or other[-1] != path[-1]:
                        raise ValueError(f"{case.name}: {held} changed a settled endpoint")
                    if len(set(other)) == 1:
                        conditions.add(held)
                        witnesses.setdefault(f"condition_{held}", {**trace, "flip_held": held, "other_D": other})
    return {
        "trigger": sorted(set(static) & absent), "condition": sorted(conditions),
        "static": static, "dynamic": dynamic, "orders": orders, "witnesses": witnesses,
        "zero_controls": zero_controls, "high_pulses": high_pulses,
    }


def check_stage(folder, net, case, label):
    cuts = split(net, case)
    pins = tuple(cuts.values())
    if (len(pins), pins.count("p")) != (int(label["pins"]), int(label["p_pins"])):
        raise ValueError(f"{folder}: first-load pins changed: {pins}")
    folder.mkdir()
    table = truth_table(folder, net, len(pins))
    result = measure(case, pins, table)
    evidence = {"cuts": list(cuts.items()), "table": table, **result}
    (folder / "arrivals.json").write_text(json.dumps(evidence, indent=2) + "\n")
    counts = {
        "orders": sum(result["orders"].values()), "pulses": sum(result["static"].values()),
        "multiple": sum(result["dynamic"].values()), "zero_controls": result["zero_controls"],
        "high_pulses": result["high_pulses"],
    }
    names = {key: " ".join(sorted(result[key])) for key in ("trigger", "condition", "static", "dynamic")}
    for key, value in {**counts, **names}.items():
        if str(value) != label[key]:
            raise ValueError(f"{folder}: {key} expected {label[key]!r}, got {value!r}")
    return {**counts, "vectors": len(table), "triggers": len(result["trigger"]), "conditions": len(result["condition"])}


def verify(out):
    if out.exists() and any(out.iterdir()):
        raise ValueError(f"Choose a new or empty output directory: {out}")
    with (HERE / "labels.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    labels = {(row["case"], row["stage"]): row for row in rows}
    suite = list(cases())
    with (HERE.parent / "labels.csv").open(newline="") as stream:
        if list(csv.reader(stream)) != [list(oracle.FIELDS)] + [list(row) for case in suite for row in case.labels]:
            raise ValueError("The settled pair labels disagree with the parent cases")
    if len(labels) != len(rows) or set(labels) != {(c.name, s) for c in suite for s in STAGES}:
        raise ValueError("Missing, extra or duplicate circuit/stage labels")
    totals = {stage: Counter() for stage in STAGES}
    for case in suite:
        folder = out / case.name
        folder.mkdir(parents=True)
        nets = lower(case.rtl, folder, full=True)
        (folder / "inputs.mem").write_text("\n".join(BINARY) + "\n")
        (folder / "tb.sv").write_text(indexed.testbench(len(case.sources), len(BINARY), "inputs.mem"))
        for model in ("top", *STAGES):
            oracle.replay_differences(folder, case, model + ".sv", case.sources, BINARY, BINARY)
        for stage in STAGES:
            totals[stage].update(check_stage(folder / stage, nets[stage], case, labels[case.name, stage]))
    return {"circuits": len(suite), "stages": totals}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--save", type=Path, help="Save lowered RTL, split netlists, pin tables and witnesses")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
