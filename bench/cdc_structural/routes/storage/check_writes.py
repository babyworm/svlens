"""Compare dynamic-write labels with exhaustive Icarus captures and Yosys FF cones."""

import json
import re
import subprocess
import tempfile
from collections import Counter
from functools import cache
from pathlib import Path

if __package__:
    from .write_cases import (
        cases,
        column_writes,
        masked_writes,
        separate_sources,
        shared_controls,
    )
else:
    from write_cases import (
        cases,
        column_writes,
        masked_writes,
        separate_sources,
        shared_controls,
    )


# Row number is {idx, en, sel, d[2:0], previous_flat[7:0]}.
LAUNCH = (("d", 0), ("d", 1), ("d", 2), ("sel", 0), ("en", 0), ("idx", 0))
STATES = 1 << 14

REPLAY = """
module replay;
    logic a = 0, rst_n = 1, i, e, s;
    logic [2:0] data;
    wire [7:0] flat;
    top dut(.*);
    initial begin
        for (int x = 0; x < 64; x++) begin
            {i,e,s,data} = x[5:0];
            #1 a = 1; #1 a = 0;
            if ({dut.idx,dut.en,dut.sel,dut.d} !== x[5:0]) $fatal(1, "Bad launch state");
            for (int prior = 0; prior < 256; prior++) begin
                INITIALIZE = prior[7:0];
                #1;
                if (flat !== prior[7:0]) $fatal(1, "Bad storage state");
                a = 1; #1 a = 0;
                $display("%02x", flat);
            end
        end
    end
endmodule
"""


def simulate(tmp, rtl):
    # Mirror the actual output concatenation when depositing an arbitrary old word.
    flat, = re.findall(r"assign\s+flat\s*=\s*([^;]+);", rtl)
    bench = REPLAY.replace("INITIALIZE", flat.replace("mem", "dut.mem"))
    (tmp / "replay.sv").write_text(bench)
    cmd = ["iverilog", "-g2012", "-s", "replay", "-o", "sim", "top.sv", "replay.sv"]
    subprocess.run(cmd, cwd=tmp, timeout=30, check=True)
    result = subprocess.check_output(["vvp", "sim"], cwd=tmp, timeout=30, text=True)
    values = bytes.fromhex(result)  # Reject X or Z at any observation.
    if len(values) != STATES:
        raise ValueError("Incomplete Icarus state table")
    return values


def influence(values, prior=None):
    rows = range(STATES) if prior is None else range(prior, STATES, 256)
    seen = set()
    for offset, (src, i) in enumerate(LAUNCH, start=8):
        changed = 0
        for state in rows:
            changed |= values[state] ^ values[state ^ (1 << offset)]
        seen.update((src, i, j) for j in range(8) if changed & (1 << j))
    return seen


def plane(rows, bit):
    """One truth-table column with state zero at the least significant bit."""
    return int("".join("1" if x & (1 << bit) else "0" for x in reversed(rows)), 2)


INPUTS = [plane(range(STATES), i) for i in range(14)]
ONES = (1 << STATES) - 1


def mapped_pins(tmp, values):
    commands = "read_slang --top top top.sv; proc; memory_map; techmap; opt_expr; check -assert; write_json net.json"
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", commands], cwd=tmp, timeout=30, check=True)
    net = json.loads((tmp / "net.json").read_bytes())["modules"]["top"]
    wires = {name: row["bits"] for name, row in net["netnames"].items()}
    if len(wires["flat"]) != 8 or len(set(wires["flat"])) != 8:
        raise ValueError("Expected eight distinct storage Q pins")
    drivers = {}
    for cell in net["cells"].values():
        if any(len(bits) != 1 for bits in cell["connections"].values()):
            raise ValueError("Yosys did not produce single-bit cells")
        ports = {key: bits[0] for key, bits in cell["connections"].items()}
        drivers[ports["Q" if "Q" in ports else "Y"]] = cell["type"], ports

    # Confirm that the six launch pins and the eight visible storage bits are FF Qs.
    inputs = {"0": (0, set()), "1": (ONES, set())}
    ports = wires["data"] + wires["s"] + wires["e"] + wires["i"]
    for index, (src, i) in enumerate(LAUNCH):
        q = wires[src][i]
        kind, pins = drivers[q]
        reset = ((kind == "$_ALDFF_PN_" and pins["AD"] == "0" and pins["L"] == wires["rst_n"][0])
                 or (kind == "$_DFF_PN0_" and pins["R"] == wires["rst_n"][0]))
        if not reset or pins["C"] != wires["a"][0] or pins["D"] != ports[index]:
            raise ValueError(f"Unexpected launch FF for {src}[{i}]")
        inputs[q] = INPUTS[8 + index], {(src, i, "data")}
    for j, q in enumerate(wires["flat"]):
        inputs[q] = INPUTS[j], set()

    @cache
    def walk(bit):
        if bit in inputs:
            return inputs[bit]
        kind, pins = drivers[bit]
        a, left = walk(pins["A"])
        if kind == "$_NOT_":
            return ONES ^ a, left
        b, right = walk(pins["B"])
        if kind == "$_AND_":
            return a & b, left | right
        if kind == "$_OR_":
            return a | b, left | right
        if kind == "$_MUX_":
            select, paths = walk(pins["S"])
            controls = {(src, i, "control") for src, i, _ in paths}
            return (a & ~select) | (b & select), left | right | controls
        raise ValueError(f"Unexpected cell in storage cone: {kind}")

    roles = set()
    for j, q in enumerate(wires["flat"]):
        kind, pins = drivers[q]
        if kind != "$_DFF_P_" or pins["C"] != wires["a"][0]:
            raise ValueError(f"Unexpected storage FF at flat[{j}]")
        column, sources = walk(pins["D"])
        delta = column ^ plane(values, j)
        if delta:
            raise ValueError(f"Icarus and Yosys differ at flat[{j}], state {(delta & -delta).bit_length() - 1}")
        roles.update((src, i, j, role) for src, i, role in sources)
    return roles


def check(name, rtl, pins):
    if set(pins) != {src for src, _ in LAUNCH}:
        raise ValueError(f"{name} has an incomplete source inventory")
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        (tmp / "top.sv").write_text(rtl)
        values = simulate(tmp, rtl)
        structural = mapped_pins(tmp, values)
    expected = {(src, i, j, role) for src, rows in pins.items() for i, j, role in rows}
    active = influence(values)
    connected = {(src, i, j) for src, i, j, _ in structural}
    if active != connected:
        raise ValueError(f"{name} functional and structural differences: {sorted(active ^ connected)}")
    if expected != structural:
        raise ValueError(f"{name} structural label differences: {sorted(expected ^ structural)}")
    return values


def verify(designs):
    seen = set()
    totals = Counter()
    for name, rtl, pins in designs:
        if name in seen:
            raise ValueError(f"Duplicate case {name}")
        seen.add(name)
        original = check(name, rtl, pins)
        split = separate_sources(rtl)
        if split == rtl or check(name + "_split_ff", split, pins) != original:
            raise ValueError(f"Splitting the launch FF changes {name}")
        active = influence(original)
        totals["active"] += len(active)
        totals["absent"] += 8 * len(LAUNCH) - len(active)
        totals["missed_zero"] += len(active - influence(original, 0))
        totals["missed_ones"] += len(active - influence(original, 255))
    print(f"Verified {len(seen)} cases in two FF layouts, {STATES} captures each. Unique labels: {dict(totals)}")


if __name__ == "__main__":
    verify(cases())
    verify(column_writes())
    verify(masked_writes())
    verify(shared_controls())
