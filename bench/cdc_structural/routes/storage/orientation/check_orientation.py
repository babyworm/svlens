"""Verify mixed packed dimensions and constrained column selectors with Icarus and Yosys."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PORTS = ("lo0", "hi0", "lo1", "hi1")


def selectors():
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    labels = {}
    for row in rows:
        columns = tuple(map(int, row["columns"].split()))
        if len(columns) != 4 or not set(columns) <= set(range(4)) or row["case"] in labels:
            raise ValueError(f"Invalid selector record {row}")
        labels[row["case"]] = row["selector"], columns
    if len(labels) != 8:
        raise ValueError("Expected eight selector patterns")
    return labels


def cases():
    """Yield name, RTL, per-source local Q offsets feeding q.D and the reset sources among them."""
    labels = selectors()
    for layout, words, lanes, lo, hi in (
        ("rows_up", "[0:1]", "[3:0]", "[1:0]", "[3:2]"),
        ("cols_up", "[1:0]", "[0:3]", "[0:1]", "[2:3]"),
    ):
        for case, (selector, columns) in labels.items():
            pins = {}
            reset = set()
            for word in (0, 1):
                for bank, field in enumerate((lo, hi)):
                    name = f"mem[{word}]{field}"
                    # Offset zero is always at the right end of the declared field.
                    pins[name] = {(c % 2) ^ (layout == "cols_up") for c in columns if c // 2 == bank}
                    if bank and pins[name]:
                        reset.add(name)
            rtl = f"""module top(input logic clk, rst_n, en, rd, bank, col,
           input logic [1:0] lo0, hi0, lo1, hi1, output logic q);
    logic {words}{lanes} mem;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin
            mem[0]{hi} <= 0;
            mem[1]{hi} <= 0;
        end else if (en) begin
            mem[0]{hi} <= hi0;
            mem[1]{hi} <= hi1;
        end
    always_ff @(posedge clk)
        if (en) begin
            mem[0]{lo} <= lo0;
            mem[1]{lo} <= lo1;
        end
    wire {lanes} word = mem[rd];
    always_ff @(posedge clk) q <= word[{selector}];
endmodule
"""
            yield f"{layout}_{case}", rtl, pins, reset


REPLAY = """
module replay;
    logic clk = 0, rst_n, en, rd, bank, col;
    logic [1:0] lo0, hi0, lo1, hi1;
    wire q;
    top dut(.*);
    initial begin
        for (int data = 0; data < 256; data++) begin
            rst_n = 1;
            en = 1;
            {hi1, lo1, hi0, lo0} = data[7:0];
            #1 clk = 1; #1 clk = 0;
            en = 0;
            for (int clear = 0; clear < 2; clear++) begin
                rst_n = !clear;
                for (int addr = 0; addr < 8; addr++) begin
                    {rd, bank, col} = addr[2:0];
                    #1 clk = 1; #1 clk = 0;
                    $display("%b", q);
                end
            end
        end
    end
endmodule
"""


def simulate(tmp, name):
    (tmp / "replay.sv").write_text(REPLAY)
    cmd = ["iverilog", "-g2012", "-s", "replay", "-o", "sim", "top.sv", "replay.sv"]
    subprocess.run(cmd, cwd=tmp, check=True, timeout=30)
    result = subprocess.check_output(["vvp", "sim"], cwd=tmp, timeout=30, text=True).splitlines()
    if len(result) != 4096:
        raise ValueError(f"Incomplete Icarus output for {name}")
    _, _, case = name.split("_", 2)
    _, columns = selectors()[case]
    for step, value in enumerate(result):
        data, held = divmod(step, 16)
        clear, address = divmod(held, 8)
        word, selector = divmod(address, 4)
        column = columns[selector]
        # Each input pair has bit zero on the right, including ascending destinations.
        bit = 4 * word + (column ^ name.startswith("cols_up_"))
        expected = 0 if clear and column >= 2 else (data >> bit) & 1
        if value != str(expected):
            raise ValueError(f"{name} disagrees at data={data}, clear={clear}, address={address}")


def storage_cone(tmp, fields):
    script = "read_slang --top top top.sv; proc; techmap; opt_expr; check -assert; write_json net.json"
    subprocess.run(["yosys", "-m", "slang", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
    net = json.loads((tmp / "net.json").read_bytes())["modules"]["top"]
    wires = {k: v["bits"] for k, v in net["netnames"].items()}
    drivers = {}
    for cell in net["cells"].values():
        ports = {port: bits[0] for port, bits in cell["connections"].items()}
        drivers[ports["Q" if "Q" in ports else "Y"]] = cell["type"], ports

    # Recover the FF identity through its load mux, independently of packed offsets.
    # Sorting these fixed paths gives row 0 low/high followed by row 1 low/high.
    inputs = {bit: (field, i) for port, field in zip(PORTS, sorted(fields), strict=True)
              for i, bit in enumerate(wires[port])}
    origins = {}
    resets = set()
    for q in wires["mem"]:
        kind, ff = drivers[q]
        op, load = drivers[ff["D"]]
        if ff["C"] != wires["clk"][0] or op != "$_MUX_" or load["A"] != q or load["S"] != wires["en"][0]:
            raise ValueError("Unexpected storage load or feedback")
        origins[q] = inputs[load["B"]]
        if ((kind == "$_ALDFF_PN_" and ff["AD"] == "0" and ff["L"] == wires["rst_n"][0])
                or (kind == "$_DFF_PN0_" and ff["R"] == wires["rst_n"][0])):
            resets.add(q)
        elif kind != "$_DFF_P_":
            raise ValueError(f"Unexpected storage FF {kind}")
    if len(set(origins.values())) != 8:
        raise ValueError("Expected eight independent source bits")

    selectors = {wires[port][0] for port in ("rd", "bank", "col")}

    def read(bit):
        if bit in origins:
            return {bit}
        op, gate = drivers[bit]
        if op != "$_MUX_" or gate["S"] not in selectors:
            raise ValueError("Unexpected gate or selector on the receiver input")
        return read(gate["A"]) | read(gate["B"])

    kind, receiver = drivers[wires["q"][0]]
    if kind != "$_DFF_P_" or receiver["C"] != wires["clk"][0]:
        raise ValueError("Expected an unreset receiver on the storage clock")
    sources = read(receiver["D"])
    actual = {field: set() for field in fields}
    for q in sources:
        field, bit = origins[q]
        actual[field].add(bit)
    return actual, {origins[q][0] for q in sources & resets}


def check(name, rtl, pins, rdc):
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        (tmp / "top.sv").write_text(rtl)
        simulate(tmp, name)
        actual = storage_cone(tmp, pins)
    if actual != (pins, rdc):
        raise ValueError(f"{name} expected {(pins, rdc)}, got {actual}")


if __name__ == "__main__":
    seen = set()
    active = reset_pairs = 0
    for name, rtl, pins, reset in cases():
        if name in seen:
            raise ValueError(f"Duplicate case {name}")
        seen.add(name)
        check(name, rtl, pins, reset)
        active += sum(map(len, pins.values()))
        reset_pairs += len(reset)
    print(f"Verified {len(seen)} designs, {active} active pin pairs, {reset_pairs} reset paths and "
          f"{4096 * len(seen)} captures")
