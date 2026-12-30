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


def runtime_reads(depth):
    """Keep the row variable while changing which column feeds the final FF."""
    rtl = next(crossings(depth))[2]
    for alias in (False, True):
        data = "word" if alias else "mem[idx]"
        for kind, expression in (("split", data), ("reduce", f"{{1'b0, ^{data}}}"),
                                 ("same", f"{{1'b0, {data}[0] ^ b2}}"), ("other", f"{{1'b0, {data}[1] ^ b2}}")):
            update = "{b2, a2}" if kind in ("split", "reduce") else "{1'b0, a2}"
            body = rtl.replace("mem[idx] <= {b2, a2};", f"mem[idx] <= {update};")
            wire = "wire [1:0] word = mem[idx];\n    " if alias else ""
            statement = wire + f"always_ff @(posedge b) y <= {expression};"
            yield kind, alias, body.replace("assign y = mem[0];", statement)


def masked_reads(depth):
    """Vary only the read column or the reachable rows of the same physical RAM."""
    msb = (depth - 1).bit_length() - 1
    for descending in (False, True):
        bounds = f"{depth - 1}:0" if descending else f"0:{depth - 1}"
        for fixed in (False, True):
            write = "mem[idx] <= {1'b0, a2};"
            if fixed:
                write = "if (sel) mem[1] <= {1'b0, a2}; else mem[idx] <= 0;"
            for join in (False, True):
                odd = int(join and fixed)
                column = int(not join and not fixed)
                addr = f"{{idx[{msb}:1], 1'b{odd}}}"
                rtl = f"""module top(input logic a, b, d, e, sel, input logic [{msb}:0] idx,
           output logic y);
    logic s1, s2, a1, a2, b1, b2;
    logic [1:0] mem [{bounds}];
    always_ff @(posedge a) begin s1 <= d; s2 <= e; end
    always_ff @(posedge b) begin
        a1 <= s1; a2 <= a1;
        b1 <= s2; b2 <= b1;
        {write}
        y <= mem[{addr}][{column}] ^ b2;
    end
endmodule
"""
                yield descending, fixed, join, rtl


def mixed(depth):
    """A static write can exercise only its own word, regardless of branch order."""
    rtl = next(crossings(depth))[2].replace("a, b, d, e,", "a, b, d, e, sel,")
    for fixed_first in (False, True):
        for join in (False, True):
            i, j = (str(depth // 2), "idx") if fixed_first else ("idx", str(depth // 2))
            second = "{1'b0, b2}" if join else "{b2, 1'b0}"
            write = f"""if (sel) mem[{i}] <= {{1'b0, a2}};
        else mem[{j}] <= {second};"""
            yield fixed_first, join, rtl.replace("mem[idx] <= {b2, a2};", write)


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


def pins(rtl, depth, *, two_writers=False):
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        opt = "opt" if two_writers else "opt_clean"
        script = f"read_slang --top top top.sv; proc; {opt}; check -assert; write_json net.json"
        subprocess.run(["yosys", "-q", "-m", "slang", "-p", script], cwd=tmp, check=True, timeout=30)
        mod = json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]
    wires = {name: v["bits"] for name, v in mod["netnames"].items()}
    cells = mod["cells"].values()
    writes = [c["connections"] for c in cells if c["type"] == "$memwr_v2"]
    assert mod["memories"]["mem"]["size"] == depth
    rd, = [c["connections"] for c in cells if c["type"] == "$memrd_v2"]
    return wires, cells, writes, rd


def single_writer(rtl, depth):
    wires, cells, writes, rd = pins(rtl, depth)
    wr, = writes
    assert wr["ADDR"] == wires["idx"] and wr["EN"] == ["1"] * len(wr["DATA"])
    return wires, cells, wr, rd


def check_join(rtl, depth, row):
    wires, cells, wr, rd = single_writer(rtl, depth)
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


def check_runtime(rtl, depth):
    wires, cells, wr, rd = single_writer(rtl, depth)
    assert rd["ADDR"] == wires["idx"] and wr["CLK"] == wires["b"]
    y, = [p for c in cells if c["type"] == "$dff"
          for p in [c["connections"]] if p["Q"] == wires["y"]]
    assert y["CLK"] == wires["b"]
    a, b = wires["a2"][0], wires["b2"][0]
    if y["D"] == rd["DATA"]:
        assert wr["DATA"] == [a, b]
        return "split"
    gate, = [c for c in cells if c["type"] in ("$xor", "$reduce_xor")]
    pins = gate["connections"]
    assert y["D"] == pins["Y"] + ["0"]
    if gate["type"] == "$reduce_xor":
        assert pins["A"] == rd["DATA"] and wr["DATA"] == [a, b]
        return "reduce"
    assert wr["DATA"] == [a, "0"] and pins["B"] == [b]
    column = rd["DATA"].index(pins["A"][0])
    return "same" if wr["DATA"][column] == a else "other"


def decode_enable(cells, wires):
    mux = {p["Y"][0]: p for c in cells if c["type"] == "$mux" for p in [c["connections"]]}

    def enabled(pin, select):
        if pin == wires["sel"][0]:
            return select
        if isinstance(pin, str):
            return int(pin)
        op = mux[pin]
        branch = "B" if enabled(op["S"][0], select) else "A"
        return enabled(op[branch][0], select)

    return enabled


def check_mixed(rtl, depth, fixed_first):
    wires, cells, writes, _ = pins(rtl, depth, two_writers=True)
    assert len(writes) == 2
    enabled = decode_enable(cells, wires)
    columns = []
    for select, name in ((1, "a2"), (0, "b2")):
        wr, = [w for w in writes if all(enabled(pin, select) for pin in w["EN"])]
        assert wr["CLK"] == wires["b"]
        assert not any(enabled(pin, 1-select) for pin in wr["EN"])
        if bool(select) == fixed_first:
            assert int("".join(reversed(wr["ADDR"])), 2) == depth // 2
        else:
            assert wr["ADDR"] == wires["idx"]
        columns.append(wr["DATA"].index(wires[name][0]))
        assert wr["DATA"][1-columns[-1]] == "0"
    return columns[0] == columns[1]


def check_masked(rtl, depth, fixed):
    wires, cells, writes, rd = pins(rtl, depth, two_writers=fixed)
    assert rd["ADDR"][1:] == wires["idx"][1:] and rd["ADDR"][0] in ("0", "1")
    ff = {tuple(c["connections"]["Q"]): c["connections"] for c in cells if c["type"] == "$dff"}
    for src, dst, clock in (("d", "s1", "a"), ("e", "s2", "a"), ("s1", "a1", "b"),
                            ("a1", "a2", "b"), ("s2", "b1", "b"), ("b1", "b2", "b")):
        reg = ff[tuple(wires[dst])]
        assert reg["D"] == wires[src] and reg["CLK"] == wires[clock]
    y = ff[tuple(wires["y"])]
    xor, = [c["connections"] for c in cells if c["type"] == "$xor"]
    assert y["CLK"] == wires["b"] and xor["Y"] == y["D"] and xor["B"] == wires["b2"]
    column = rd["DATA"].index(xor["A"][0])
    data, = [w for w in writes if wires["a2"][0] in w["DATA"]]
    assert data["DATA"] == wires["a2"] + ["0"] and data["CLK"] == wires["b"]
    if fixed:
        assert int("".join(reversed(data["ADDR"])), 2) == 1
        clear, = [w for w in writes if w != data]
        assert clear["ADDR"] == wires["idx"] and clear["DATA"] == ["0", "0"]
        enabled = decode_enable(cells, wires)
        assert clear["CLK"] == wires["b"]
        for select in (0, 1):
            assert all(enabled(pin, select) == select for pin in data["EN"])
            assert all(enabled(pin, select) == 1 - select for pin in clear["EN"])
        return column == 0 and rd["ADDR"][0] == "1"
    assert len(writes) == 1 and data["ADDR"] == wires["idx"] and data["EN"] == ["1", "1"]
    return column == 0


def check_reset(rtl, depth, bit=None):
    wires, cells, wr, rd = single_writer(rtl, depth)
    reg, = [c["connections"] for c in cells if c["type"] in ("$aldff", "$adff")]
    assert reg.get("ALOAD", reg.get("ARST")) == wires["rst_n"]
    assert wr["CLK"] == reg["CLK"] == wires["clk"] and rd["DATA"] == wires["seen"]
    selected = range(len(wires["d"])) if bit is None else [bit]
    assert reg["Q"] == [wires["d"][i] for i in selected]
    assert reg["D"] == [wires["val"][i] for i in selected]
    if bit is not None:
        other, = [c["connections"] for c in cells if c["type"] == "$dffe"]
        assert other["CLK"] == reg["CLK"] and other["EN"] == wires["rst_n"]
        assert other["Q"] == [wires["d"][1 - bit]] and other["D"] == [wires["val"][1 - bit]]
    return [(i, j) for i in selected for j, target in enumerate(wr["DATA"]) if wires["d"][i] == target]


if __name__ == "__main__":
    for depth in DEPTHS:
        for row, join, rtl in crossings(depth):
            assert check_join(rtl, depth, row) == join
        for kind, _, rtl in runtime_reads(depth):
            assert check_runtime(rtl, depth) == kind
        for fixed, join, rtl in mixed(depth):
            assert check_mixed(rtl, depth, fixed) == join
        for width in (1, 2):
            assert check_reset(reset(depth, width), depth) == [(i, i + 1) for i in range(width)]
        print(depth, "10 joins, 10 disjoint pairs, 2 reset routes")
    for bit in (0, 1):
        assert check_reset(reset(257, 2, bit), 257, bit) == [(bit, bit + 1)]
    print("257 rows, 2 partially reset sources")
    for depth in (1024, 65536):
        for _, fixed, join, rtl in masked_reads(depth):
            assert check_masked(rtl, depth, fixed) == join
        print(depth, "4 masked joins, 4 disjoint pairs")
