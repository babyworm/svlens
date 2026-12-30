"""Derive memory column joins from independent D/Q and memory pins."""

import json
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

DEPTHS = (256, 257, 512, 65536)


def crossings(depth):
    for row in (None, 0, depth // 2, depth - 1):
        for join in (False, True):
            if row is None:
                expr = "{1'b0, b2 ^ a2}" if join else "{b2, a2}"
                output = "assign y = mem[0];"
            else:
                expr = "{1'b0, a2}"
                output = f"always_ff @(posedge b) y <= {{1'b0, mem[{row}][{0 if join else 1}] ^ b2}};"
            rtl = f"""module top(input logic a, b, d, e, input logic [{(depth - 1).bit_length()-1}:0] idx,
           output logic [1:0] y);
    logic s1, s2, a1, a2, b1, b2;
    logic [1:0] mem [0:{depth - 1}];
    always_ff @(posedge a) begin s1 <= d; s2 <= e; end
    always_ff @(posedge b) begin
        a1 <= s1; a2 <= a1;
        b1 <= s2; b2 <= b1;
        mem[idx] <= {expr};
    end
    {output}
endmodule
"""
            yield row, join, rtl


def reset(depth, width, bit=None):
    target = "d" if bit is None else f"d[{bit}]"
    high = "2'b00" if width == 1 else "1'b0"
    return f"""module top(input logic clk, rst_n, input logic [{width - 1}:0] val,
           input logic [{(depth - 1).bit_length()-1}:0] idx, output logic [3:0] seen);
    logic [{width - 1}:0] d;
    logic [3:0] mem [0:{depth - 1}];
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) {target} <= '0; else d <= val;
    always_ff @(posedge clk) mem[idx] <= {{{high}, d, 1'b0}};
    assign seen = mem[idx];
endmodule
"""


def pins(rtl, depth):
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        script = "read_slang --top top top.sv; proc; opt_clean; check -assert; write_json net.json"
        subprocess.run(["yosys", "-q", "-m", "slang", "-p", script], cwd=tmp, check=True, timeout=30)
        mod = json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]
    wires = {name: v["bits"] for name, v in mod["netnames"].items()}
    cells = mod["cells"].values()
    wr, = [c["connections"] for c in cells if c["type"] == "$memwr_v2"]
    rd, = [c["connections"] for c in cells if c["type"] == "$memrd_v2"]
    assert mod["memories"]["mem"]["size"] == depth
    assert wr["ADDR"] == wires["idx"] and wr["EN"] == ["1"] * len(wr["DATA"])
    return wires, cells, wr, rd


def check_join(rtl, depth, row):
    wires, cells, wr, rd = pins(rtl, depth)
    ff = {tuple(c["connections"]["Q"]): c["connections"] for c in cells if c["type"] == "$dff"}
    for src, dst, clk in (("d", "s1", "a"), ("e", "s2", "a"), ("s1", "a1", "b"),
                          ("a1", "a2", "b"), ("s2", "b1", "b"), ("b1", "b2", "b")):
        reg = ff[tuple(wires[dst])]
        assert reg["D"] == wires[src] and reg["CLK"] == wires[clk]
    assert wr["CLK"] == wires["b"]
    assert int("".join(reversed(rd["ADDR"])), 2) == (row or 0)
    xor = {p["Y"][0]: {p["A"][0], p["B"][0]} for c in cells if c["type"] == "$xor"
           for p in [c["connections"]]}
    a, b = wires["a2"][0], wires["b2"][0]
    data = wr["DATA"]
    if row is None:
        assert rd["DATA"] == wires["y"]
        assert data == [a, b] or data[1] == "0" and xor[data[0]] == {a, b}
        return data != [a, b]
    reg = ff[tuple(wires["y"])]
    assert reg["CLK"] == wires["b"] and data == [a, "0"]
    inputs = xor[reg["D"][0]]
    assert b in inputs
    pin, = inputs - {b}
    return data[rd["DATA"].index(pin)] == a


def check_reset(rtl, depth, bit=None):
    wires, cells, wr, rd = pins(rtl, depth)
    reg, = [c["connections"] for c in cells if c["type"] in ("$aldff", "$adff")]
    assert reg.get("ALOAD", reg.get("ARST")) == wires["rst_n"]
    assert wr["CLK"] == reg["CLK"] == wires["clk"] and rd["DATA"] == wires["seen"]
    selected = range(len(wires["d"])) if bit is None else [bit]
    assert reg["Q"] == [wires["d"][i] for i in selected]
    assert reg["D"] == [wires["val"][i] for i in selected]
    return [(i, j) for i in selected for j, target in enumerate(wr["DATA"]) if wires["d"][i] == target]


if __name__ == "__main__":
    for depth in DEPTHS:
        for row, join, rtl in crossings(depth):
            assert check_join(rtl, depth, row) == join
        for width in (1, 2):
            assert check_reset(reset(depth, width), depth) == [(i, i + 1) for i in range(width)]
        print(depth, "4 joins, 4 disjoint pairs, 2 reset routes")
    for bit in (0, 1):
        assert check_reset(reset(257, 2, bit), 257, bit) == [(bit, bit + 1)]
    print("257 rows, 2 partially reset sources")
