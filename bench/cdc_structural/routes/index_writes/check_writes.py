"""Verify dynamic write targets, address controls and retention on one capture edge."""

import argparse
import csv
import json
import subprocess
import sys
import tempfile
from collections import Counter
from functools import cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate


def examples():
    names = set()
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if not name or name in names or None in row or None in row.values():
                raise ValueError(f"Bad write case {row}")
            names.add(name)
            words = [row[f"at{a:02b}"] for a in range(4)]
            if any(len(word) != 4 or set(word) - set(".LH0") for word in words):
                raise ValueError(f"{name}: expected four operations for each address")
            # Each column describes one local D offset over all four addresses.
            columns = tuple(zip(*(reversed(word) for word in words)))
            yield name, row, columns


def design(row, split):
    if split:
        launch = """    logic p0, p1, a0, a1;
    always_ff @(posedge src_clk) begin
        p0 <= din[0]; p1 <= din[1]; a0 <= ain[0]; a1 <= ain[1];
    end
    wire [1:0] p = {p1, p0};
    wire [1:0] addr = {a1, a0};"""
    else:
        launch = """    logic [1:0] p, addr;
    always_ff @(posedge src_clk) begin
        p <= din;
        addr <= ain;
    end"""
    return f"""module top(input logic src_clk, dst_clk, input logic [1:0] din, ain, output logic [{row["range"]}] q);
{launch}
    always_ff @(posedge dst_clk) begin
        {row["write"]}
    end
endmodule
"""


def extra_pins(row):
    """Structural-only pins include address and feedback arcs in the sliding writes."""
    for item in row["mapped_extra"].split():
        left, right = item.split(">")
        src = {"a": "addr", "q": "q"}.get(left[0], "p")
        i, j = int(left if src == "p" else left[1:]), int(right)
        if j not in range(4) or (i != j if src == "q" else i not in range(2)):
            raise ValueError(f"Invalid mapped-only path {item}")
        yield src, i, j


def cases(*, split=False, view="settled"):
    """Yield standalone RTL and Q-to-D (source offset, destination offset, role) sets."""
    if view not in ("settled", "mapped"):
        raise ValueError(f"Unknown view {view}")
    for name, row, columns in examples():
        pins = {"p": set(), "addr": set()}
        for j, column in enumerate(columns):
            for i, token in enumerate("LH"):
                if token in column:
                    pins["p"].add((i, j, "data"))
                if any(column[a] != column[a ^ (1 << i)] for a in range(4)):
                    pins["addr"].add((i, j, "control"))
        if view == "mapped":
            for src, i, j in extra_pins(row):
                if src == "q":
                    continue
                pin = (i, j, "data" if src == "p" else "control")
                if pin in pins[src]:
                    raise ValueError(f"{name}: repeated mapped-only path {src} {pin}")
                pins[src].add(pin)
        if split:
            pins = {
                f"{src[0]}{i}": {(0, j, role) for bit, j, role in rows if bit == i}
                for src, rows in pins.items()
                for i in range(2)
            }
        yield name, design(row, split), pins


def holds():
    """Yield each case and the addresses retaining each previous q offset."""
    for name, _, columns in examples():
        yield name, {j: {a for a, op in enumerate(col) if op == "."} for j, col in enumerate(columns)}


# One cycle for every {address, data, previous q}. Include unreachable power-up states.
BENCH = """
module tb;
    logic src_clk = 0, dst_clk = 0;
    logic [1:0] din, ain;
    wire [3:0] q;
    top dut(.*);
    initial begin
        for (int x = 0; x < 256; x++) begin
            {ain, din} = x[7:4];
            #1 src_clk = 1; #1 src_clk = 0;
            $deposit(dut.q, x[3:0]);
            #1;
            if (q !== x[3:0]) $fatal(1, "Failed to set prior q");
            dst_clk = 1; #1 dst_clk = 0;
            $display("%b", q);
        end
    end
endmodule
"""


def expected(columns, state):
    tokens = {"0": 0, "L": (state >> 4) & 1, "H": (state >> 5) & 1}
    result = 0
    for j, column in enumerate(columns):
        token = column[state >> 6]
        bit = (state >> j) & 1 if token == "." else tokens[token]
        result |= bit << j
    return result


def replay(tmp, model, columns, retained):
    words = [int(line, 2) for line in simulate(tmp, model, BENCH)]
    if len(words) != 256:
        raise ValueError(f"{model}: incomplete simulation")
    for x, value in enumerate(words):
        if value != expected(columns, x):
            raise ValueError(
                f"{model}: state {x:08b} yielded {value:04b}, expected {expected(columns, x):04b}"
            )
        for j in range(4):
            delta = 1 << j if x >> 6 in retained[j] else 0
            if value ^ words[x ^ (1 << j)] != delta:
                raise ValueError(f"{model}: wrong feedback from q offset {j} at state {x:08b}")
    return words


def influence(words, prior=None):
    rows = range(256) if prior is None else range(prior, 256, 16)
    pins = {"p": set(), "addr": set()}
    for src, shift, role in (("p", 4, "data"), ("addr", 6, "control")):
        for i in range(2):
            delta = 0
            for x in rows:
                delta |= words[x] ^ words[x ^ (1 << (shift + i))]
            pins[src].update((i, j, role) for j in range(4) if delta & (1 << j))
    return pins


def mapped_pins(tmp, feedback):
    commands = (
        "read_slang --top top top.sv; proc; techmap; opt_expr; check -assert; "
        "write_json gates.json; write_verilog -noattr gates.sv"
    )
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", commands], cwd=tmp, check=True, timeout=30)
    module = json.loads((tmp / "gates.json").read_bytes())["modules"]["top"]
    ports = {name: row["bits"] for name, row in module["ports"].items()}
    drivers = {}
    for cell in module["cells"].values():
        if any(len(bits) != 1 for bits in cell["connections"].values()):
            raise ValueError("Expected single-bit cells")
        pins = {key: value[0] for key, value in cell["connections"].items()}
        output = pins["Q" if "Q" in pins else "Y"]
        if output in drivers:
            raise ValueError("Multiple drivers on mapped wire")
        drivers[output] = cell["type"], pins

    # Resolve surviving launch FFs by their input and clock, even after renaming.
    inputs = {
        wire: (src, i) for port, src in (("din", "p"), ("ain", "addr")) for i, wire in enumerate(ports[port])
    }
    previous = {wire: ("q", j) for j, wire in enumerate(ports["q"])}
    if len(previous) != 4:
        raise ValueError("Expected four distinct capture FFs")

    @cache
    def walk(wire):
        if wire in ("0", "1", "x"):
            return set()
        if wire in previous:
            return {previous[wire]}
        kind, pins = drivers[wire]
        if kind == "$_DFF_P_" and [pins["C"]] == ports["src_clk"]:
            return {inputs[pins["D"]]}
        if kind not in ("$_MUX_", "$_NOT_", "$_AND_"):
            raise ValueError(f"Unexpected cell in capture cone: {kind}")
        return set.union(*(walk(bit) for port, bit in pins.items() if port != "Y"))

    result = {"p": set(), "addr": set()}
    for j, wire in enumerate(ports["q"]):
        kind, pins = drivers[wire]
        if kind != "$_DFF_P_" or [pins["C"]] != ports["dst_clk"]:
            raise ValueError(f"Expected destination FF at q offset {j}")
        upstream = walk(pins["D"])
        if {i for src, i in upstream if src == "q"} != ({j} if j in feedback else set()):
            raise ValueError(f"Wrong feedback pins at q offset {j}")
        for src, i in upstream:
            if src != "q":
                result[src].add((i, j, "data" if src == "p" else "control"))
    return result


def canonical(pins, split):
    if not split:
        return pins
    if set(pins) != {"p0", "p1", "a0", "a1"}:
        raise ValueError("Incomplete scalar launch inventory")
    result = {"p": set(), "addr": set()}
    for src, rows in pins.items():
        for bit, j, role in rows:
            if bit != 0:
                raise ValueError("Nonzero offset on scalar source")
            result["p" if src[0] == "p" else "addr"].add((int(src[1]), j, role))
    return result


def verify(rtl_only=False):
    columns = {name: cols for name, _, cols in examples()}
    retained = dict(holds())
    feedback = {}
    for name, row, _ in examples():
        live = {j for j, addrs in retained[name].items() if addrs}
        extra = {j for src, _, j in extra_pins(row) if src == "q"}
        if live & extra:
            raise ValueError(f"{name}: repeated mapped-only feedback")
        feedback[name] = live | extra
    totals = Counter()
    for split in (False, True):
        structural = {k: canonical(pins, split) for k, _, pins in cases(split=split, view="mapped")}
        for name, rtl, pins in cases(split=split):
            with tempfile.TemporaryDirectory(prefix=f"{name}_") as folder:
                tmp = Path(folder)
                (tmp / "top.sv").write_text(rtl)
                words = replay(tmp, "top.sv", columns[name], retained[name])
                active = influence(words)
                if active != canonical(pins, split):
                    raise ValueError(f"{name}: unexpected settled pins {active}")
                if not rtl_only:
                    actual = mapped_pins(tmp, feedback[name])
                    if actual != structural[name]:
                        raise ValueError(f"{name}: unexpected mapped pins {actual}")
                    replay(tmp, "gates.sv", columns[name], retained[name])
            if split:
                continue
            zero = influence(words, 0)
            for src in active:
                totals[src] += len(active[src])
                totals["absent"] += 8 - len(active[src])
                totals["missed_zero"] += len(active[src] - zero[src])
                if not rtl_only:
                    totals[src + "_extra"] += len(structural[name][src] - active[src])
            totals["holds"] += sum(map(len, retained[name].values()))
    print(
        f"Verified {len(columns)} writes in two FF layouts, 256 captures each. Unique labels: {dict(totals)}"
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rtl-only", action="store_true", help="skip Slang and mapped netlist checks")
    verify(parser.parse_args().rtl_only)
