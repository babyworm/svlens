"""Verify selection, padding and ordered writes on a combinational packed array."""

import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[3]))

from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate
from bench.opentitan.hold_flash.flash import index
from bench.opentitan.word_index.check_top import trace_gates

# Input order is also the order in which the simulator flips each source bit.
SOURCES = (
    ("value0", "value_q", 0, "data"),
    ("value1", "value_q", 1, "data"),
    ("idx", "idx", 0, "control"),
    ("en", "en", 0, "control"),
    ("prior", "prior", 0, "data"),
)


def examples():
    names = set()
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if not name or name in names or None in row or None in row.values():
                raise ValueError(f"Invalid case {row}")
            names.add(name)
            yield row


def design(updates):
    body = updates.replace("; ", ";\n        ")
    return f"""module top(input logic src_clk, dst_clk, input logic [4:0] din, output logic [7:0] q);
    logic [1:0] value_q;
    logic idx, en, prior;
    logic [1:0][3:0] words;
    always_ff @(posedge src_clk) begin
        value_q <= din[1:0];
        idx <= din[2];
        en <= din[3];
        prior <= din[4];
    end
    always_comb begin
        {body}
    end
    always_ff @(posedge dst_clk) q <= words;
endmodule
"""


def offsets(text):
    if text == "-":
        return set()
    if not text or set(text) - set("01234567") or len(set(text)) != len(text):
        raise ValueError(f"Invalid destination offsets {text}")
    return set(map(int, text))


def labels(row, view):
    active = {col: offsets(row[col]) for col, *_ in SOURCES}
    if view == "mapped" and row["mapped_extra"] != "-":
        for item in row["mapped_extra"].split():
            key, digits = item.split("=")
            extra = offsets(digits)
            if extra & active[key]:
                raise ValueError(f"Repeated offset in {item}")
            active[key].update(extra)
    result = {src: set() for _, src, _, _ in SOURCES}
    for col, src, i, role in SOURCES:
        result[src].update((i, j, role) for j in active[col])
    return result


def cases(*, view="mapped"):
    """Yield name, standalone RTL and per-source (Q offset, D offset, role) sets."""
    if view not in ("mapped", "settled"):
        raise ValueError(f"Unknown view {view}")
    for row in examples():
        yield row["name"], design(row["updates"]), labels(row, view)


BENCH = """
module tb;
    logic src_clk = 0, dst_clk = 0;
    logic [4:0] din;
    wire [7:0] q;
    top dut(.*);
    initial for (int x = 0; x < 32; x++) begin
        din = x[4:0];
        #1 src_clk = 1; #1 src_clk = 0;
        #1 dst_clk = 1; #1 dst_clk = 0;
        $display("%b", q);
    end
endmodule
"""


def replay(tmp, model, row):
    words = simulate(tmp, model, BENCH)
    if len(words) != 32:
        raise ValueError(f"{row['name']}: incomplete replay on {model}")
    for x, actual in enumerate(words):
        # The four patterns are in {en, idx} order. L/H/P are the other input bits.
        pattern = row[f"at{(x >> 2) & 3:02b}"]
        tokens = {"0": "0", "1": "1", "L": str(x & 1), "H": str((x >> 1) & 1), "P": str(x >> 4)}
        if len(pattern) != 8 or actual != "".join(tokens[k] for k in pattern):
            raise ValueError(f"{row['name']}: {model} input {x:05b} gave {actual} for pattern {pattern}")
    return [int(word, 2) for word in words]


def influence(words):
    result = {src: set() for _, src, _, _ in SOURCES}
    for k, (_, src, i, role) in enumerate(SOURCES):
        changed = 0
        for state, value in enumerate(words):
            changed |= value ^ words[state ^ (1 << k)]
        result[src].update((i, j, role) for j in range(8) if changed & (1 << j))
    return result


def map_pins(tmp):
    cmd = (
        "read_slang --top top top.sv; proc; techmap; opt_expr; opt_clean; check -assert; "
        "write_json mapped.json; write_verilog -noattr mapped.sv"
    )
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", cmd], cwd=tmp, timeout=20, check=True)
    net = json.loads((tmp / "mapped.json").read_bytes())["modules"]["top"]
    drivers = index(net)
    ports = {k: v["bits"] for k, v in net["ports"].items()}

    # Locate each surviving launch Q by its D connection. Dead sources may be removed.
    origins = {}
    for cell in net["cells"].values():
        pins = cell["connections"]
        if cell["type"] == "$_DFF_P_" and pins["C"] == ports["src_clk"]:
            k = ports["din"].index(pins["D"][0])
            if k in origins:
                raise ValueError(f"Duplicate launch FF at input {k}")
            origins[k] = pins["Q"]
    targets = []
    for b in ports["q"]:
        _, cell, _ = drivers[b]
        if cell["type"] != "$_DFF_P_" or cell["connections"]["C"] != ports["dst_clk"]:
            raise ValueError("Expected a capture FF on dst_clk")
        targets.append(cell["connections"]["D"][0])
    routes = trace_gates(drivers, origins, targets, ports["din"])
    result = {src: set() for _, src, _, _ in SOURCES}
    for k, pairs in routes.items():
        _, src, i, role = SOURCES[k]
        result[src].update((i, j, role) for _, j in pairs)
    return result


def verify():
    counts = {"mapped": 0, "settled": 0}
    for row in examples():
        name = row["name"]
        with tempfile.TemporaryDirectory(prefix="padding_") as folder:
            tmp = Path(folder)
            (tmp / "top.sv").write_text(design(row["updates"]))
            rtl = replay(tmp, "top.sv", row)
            pins = map_pins(tmp)
            replay(tmp, "mapped.sv", row)
        for view, actual in (("settled", influence(rtl)), ("mapped", pins)):
            expected = labels(row, view)
            if actual != expected:
                raise ValueError(f"{name}: {view} got {actual}, expected {expected}")
            counts[view] += sum(map(len, actual.values()))
    print(
        f"Verified {len(list(examples()))} circuits, 32 inputs each on RTL and mapped netlists. Pins: {counts}"
    )


if __name__ == "__main__":
    verify()
