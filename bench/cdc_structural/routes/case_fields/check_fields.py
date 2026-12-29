"""Compare four-bit case selectors against RTL, SAT and synthesized control pins."""

import csv
import json
import re
import sys
import tempfile
from collections import Counter
from itertools import product
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.tasks.bindings.boundaries.check_stages import STAGES
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate, yosys


def rows(filename):
    records = {}
    with (HERE / filename).open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if not name or name in records or None in row or None in row.values():
                raise ValueError(f"Invalid {filename} row {row}")
            records[name] = row
    return records


def labels():
    designs, checks = rows("designs.csv"), rows("labels.csv")
    if not designs or designs.keys() != checks.keys():
        raise ValueError("Expected exactly one label for each circuit")
    for name, design in designs.items():
        items = design["items"].replace("; ", ";\n            ")
        rtl = f"""module top(input logic src_clk, dst_clk, input logic [3:0] din, output logic q);
    logic {design["declaration"]} src;
    always_ff @(posedge src_clk) src <= din;
    always_ff @(posedge dst_clk) begin
        {design["kind"]} ({design["selector"]})
            {items}
            default: q <= 1'b0;
        endcase
    end
endmodule
"""
        check = checks[name]
        lanes = {}
        for view in ("settled", "four_state", "proc"):
            offsets = list(map(int, check[view].split()))
            if offsets != sorted(set(offsets)) or not set(offsets) <= set(range(4)):
                raise ValueError(f"{name}: invalid {view} offsets")
            lanes[view] = set(offsets)
        yield name, rtl, re.compile(check["one_when"]), lanes


def cases(view="proc"):
    """Yield name, standalone RTL and offsets counting from the right end of src."""
    if view not in (*STAGES, "settled", "four_state"):
        raise ValueError(f"Unknown view {view}")
    for name, rtl, _, lanes in labels():
        # All three synthesis stages must agree on the pins in this corpus.
        yield name, rtl, lanes["proc" if view in STAGES else view]


BENCH = """
module tb;
    logic src_clk = 0, dst_clk = 0;
    logic [3:0] din;
    wire q;
    top dut(.*);
    initial for (int state = 0; state < 256; ++state) begin
        for (int bitno = 0; bitno < 4; ++bitno)
            case (state[bitno*2 +: 2])
                0: din[bitno] = 1'b0;
                1: din[bitno] = 1'b1;
                2: din[bitno] = 1'bx;
                3: din[bitno] = 1'bz;
            endcase
        #1 src_clk = 1; #1 src_clk = 0;
        #1 dst_clk = 1; #1 dst_clk = 0;
        $display("%b %b", din, q);
    end
endmodule
"""


def replay(tmp, filename):
    output = simulate(tmp, filename, BENCH)
    table = dict(line.split() for line in output)
    expected = {"".join(s) for s in product("01xz", repeat=4)}
    if len(output) != len(expected) or table.keys() != expected:
        raise ValueError(f"Incomplete replay of {filename}")
    return table


def influence(table, alphabet):
    # A lane participates if two states differing only there give distinct q.
    groups = [{} for _ in range(4)]
    allowed = set(alphabet)
    result = set()
    for state, q in table.items():
        if not set(state) <= allowed:
            continue
        for i, seen in enumerate(groups):
            if seen.setdefault(state[:i] + state[i + 1 :], q) != q:
                result.add(3 - i)
    return result


def control_pins(top):
    wires = {key: net["bits"] for key, net in top["netnames"].items()}
    if wires["q"] == ["0"]:  # opt removes the constant receiver in all_zero.
        return set()
    drivers = {}
    for cell in top["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind in ("$dff", "$sdff"):
            if int(cell["parameters"]["CLK_POLARITY"], 2) != 1:
                raise ValueError("Expected a rising edge")
            outputs = pins["Q"]
        elif kind in ("$mux", "$reduce_or", "$logic_not", "$eq") and len(pins["Y"]) == 1:
            outputs = pins["Y"]
        else:
            raise ValueError(f"Unexpected gate {kind}")
        for bit in outputs:
            if bit in drivers:
                raise ValueError("Multiple drivers in selector cone")
            drivers[bit] = kind, pins

    kind, src = drivers[wires["src"][0]]
    if (
        kind != "$dff"
        or src["CLK"] != wires["src_clk"]
        or src["Q"] != wires["src"]
        or src["D"] != wires["din"]
    ):
        raise ValueError("Wrong launch wiring")
    (dest,) = wires["q"]
    kind, dst = drivers[dest]
    if kind not in ("$dff", "$sdff") or dst["CLK"] != wires["dst_clk"]:
        raise ValueError("Wrong capture wiring")
    stack = [(dst["D"][0], False)] + [(bit, True) for bit in dst.get("SRST", [])]
    offsets = set()
    visited = set()
    while stack:
        bit, control = stack.pop()
        if bit in ("0", "1") or (bit, control) in visited:
            continue
        visited.add((bit, control))
        if bit in src["Q"]:
            if not control:
                raise ValueError("A launch bit reached a data pin")
            offsets.add(src["Q"].index(bit))
            continue
        _, gate = drivers[bit]
        if "Q" in gate:
            raise ValueError("Unexpected intermediate FF")
        for port, inputs in gate.items():
            if port != "Y":
                stack.extend((pin, control or port == "S") for pin in inputs)
    return offsets


def verify(name, rtl, pattern, lanes, tmp, counts):
    (tmp / "top.sv").write_text(rtl)
    table = replay(tmp, "top.sv")
    for state, q in table.items():
        expected = "1" if pattern.fullmatch(state) else "0"
        if q != expected:
            raise ValueError(f"{name} RTL: unexpected q={q} at {state}")
    for view, alphabet in (("settled", "01"), ("four_state", "01xz")):
        if influence(table, alphabet) != lanes[view]:
            raise ValueError(f"{name}: wrong {view} lanes")
        counts[view] += len(lanes[view])

    binary = {s: q for s, q in table.items() if set(s) <= {"0", "1"}}
    commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "design -save raw"]
    for stage, command in STAGES.items():
        commands += ["design -load raw", command, "check -assert", f"write_json {stage}.json"]
        commands.append(f"write_verilog -noattr {stage}.sv")
        if stage == "proc":
            # The destination starts unconstrained. Its first sample must match the initial src.
            for state, bit in binary.items():
                commands.append(f"sat -seq 2 -set-init src 4'b{state} -prove-skip 1 -prove q {bit} -verify")
    yosys(tmp, "; ".join(commands))
    counts["sat"] += len(binary)
    counts["rtl"] += len(table)
    for stage in STAGES:
        module = json.loads((tmp / f"{stage}.json").read_text())["modules"]["top"]
        pins = control_pins(module)
        if pins != lanes["proc"]:
            raise ValueError(f"{name} {stage}: expected {lanes['proc']}, got {pins}")
        counts[stage] += len(pins)
        for state, q in replay(tmp, f"{stage}.sv").items():
            if state in binary:
                if q != binary[state]:
                    raise ValueError(f"{name} {stage}: unexpected q={q} at {state}")
                counts["binary_replays"] += 1
            elif q != table[state]:
                counts[stage + "_xz_differences"] += 1


if __name__ == "__main__":
    totals = Counter()
    with tempfile.TemporaryDirectory() as work:
        for entry in labels():
            verify(*entry, Path(work), totals)
            totals["cases"] += 1
    print(dict(totals))
