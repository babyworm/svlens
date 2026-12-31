"""Check RAM read columns at the receiving D pins and at a second RAM."""

import json
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory


def copy():
    return """module top(input logic a, b, input logic [8:0] wa, ra, wb,
           input logic [3:0] data, output logic [3:0] q);
    logic [3:0] mem[0:256], second[0:511];
    always_ff @(posedge a) mem[wa] <= data;
    always_ff @(posedge b) second[wb] <= mem[ra];
    assign q = second[0];
endmodule
"""


def dual():
    return """module top(input logic a, b, input logic [8:0] wa, wb,
           input logic [3:0] da, db, output logic [3:0] qa, qb);
    logic [3:0] mem[0:511];
    always @(posedge a) begin
        mem[wa] <= da;
        qa <= mem[wa];
    end
    always @(posedge b) begin
        mem[wb] <= db;
        qb <= mem[wb];
    end
endmodule
"""


def reset():
    return """module top(input logic clk, rst_n, input logic [8:0] idx,
           input logic [3:0] d, output logic [1:0] q);
    logic [3:0] mem[0:256];
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) mem <= '{default:'0}; else mem[idx] <= d;
    always_ff @(posedge clk) q <= mem[idx][2:1];
endmodule
"""


def split(depth, lo, *, fixed=False, alias=False, high_first=False):
    address = (depth - 1).bit_length()
    read = str(depth // 2) if fixed else "idx"
    value = "word" if alias else f"mem[{read}]"
    wire = f"wire [7:0] word = mem[{read}];" if alias else ""
    writes = ["always @(posedge a) mem[wa][3:0] <= r[3:0];",
              "always @(posedge b) mem[wb][7:4] <= r[7:4];"]
    if high_first:
        writes.reverse()
    return f"""module top(input logic a, b, c, input logic [{address - 1}:0] idx, wa, wb,
           input logic [7:0] data, output logic [3:0] q);
    logic [7:0] mem [0:{depth - 1}], r;
    always_ff @(posedge c) r <= data;
    {writes[0]}
    {writes[1]}
    {wire}
    always_ff @(posedge b) q <= {value}[{lo + 3}:{lo}];
endmodule
"""


def split_cases():
    for depth in (256, 257, 512):
        for lo in (0, 2, 4):
            for fixed in (False, True):
                for alias in (False, True):
                    for high_first in (False, True):
                        rtl = split(depth, lo, fixed=fixed, alias=alias, high_first=high_first)
                        yield depth, lo, fixed, alias, high_first, rtl


def split_joins():
    for depth in (256, 257, 512):
        for capture in (False, True):
            for bit in (2, 3):
                hop = "logic [3:0] word; always_ff @(posedge b) word <= mem[idx];" if capture else ""
                name = "word" if capture else "mem[idx]"
                yield depth, bit, capture, f"""module top(input logic a, b, d, e,
           input logic [{(depth - 1).bit_length() - 1}:0] wa, idx, output logic y);
    logic s1, s2, a1, a2, b1, b2;
    logic [3:0] mem [0:{depth - 1}];
    always_ff @(posedge a) begin s1 <= d; s2 <= e; end
    always_ff @(posedge b) begin
        a1 <= s1; a2 <= a1;
        b1 <= s2; b2 <= b1;
        mem[wa][3:2] <= {{a2, 1'b0}};
        mem[wa][1:0] <= 2'b00;
    end
    {hop}
    always_ff @(posedge b) y <= {name}[{bit}] ^ b2;
endmodule
"""


def fixed_bank(lanes, shared):
    width = 8 * lanes
    hi = 7 if shared else width - 1
    source = "payload" if shared else "payload[8*i +: 8]"
    return f"""module top(input logic a, b, rst_n, input logic [{hi}:0] d,
           input logic [{lanes - 1}:0] enable, output logic [{width - 1}:0] q);
    logic [{hi}:0] payload;
    logic [{width - 1}:0] bank[1];
    always_ff @(posedge a) payload <= d;
    always_ff @(posedge b or negedge rst_n) begin
        if (!rst_n) bank[0] <= '0;
        else for (int i = 0; i < {lanes}; i++)
            if (enable[i]) bank[0][8*i +: 8] <= {source};
    end
    assign q = bank[0];
endmodule
"""


def windows(*, masked=False):
    shapes = [
        ("{sel,2'b00} +: 4", 4, (0, 4)),
        ("{1'b0,sel,1'b0} +: 4", 4, (0, 2)),
        ("{sel,2'b11} -: 4", 4, (0, 4)),
        ("{sel,2'b10}", 1, (2, 6)),
    ]
    for depth in ((512, 1024) if masked else (256, 257, 512)):
        msb = (depth - 1).bit_length() - 1
        read = f"mem[{{row[{msb}:1], 1'b0}}]" if masked else "mem[row]"
        for alias in (False, True):
            for index, width, starts in shapes:
                wire = f"wire [7:0] word = {read};" if alias else ""
                value = "word" if alias else read
                rtl = f"""module top(input logic a, b, c, s, input logic [{msb}:0] idx, wa,
           input logic [7:0] data, output logic [{width - 1}:0] q);
    logic [7:0] mem [0:{depth - 1}];
    logic [{msb}:0] row;
    logic sel;
    always_ff @(posedge c) begin row <= idx; sel <= s; end
    always_ff @(posedge a) mem[wa] <= data;
    {wire}
    always_ff @(posedge b) q <= {value}[{index}];
endmodule
"""
                yield depth, alias, width, starts, rtl


def netlist(text):
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(text)
        script = "read_slang --top top top.sv; proc; opt_clean; check -assert; write_json net.json"
        subprocess.run(["yosys", "-q", "-m", "slang", "-p", script], cwd=tmp, check=True, timeout=30)
        return json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]


def wires(module):
    return {k: v["bits"] for k, v in module["netnames"].items()}


def pins(module, kind, name="mem"):
    return [c["connections"] for c in module["cells"].values() if c["type"] == kind
            and c["parameters"].get("MEMID", "") in ("", "\\" + name)]


def check_copy():
    m = netlist(copy())
    n = wires(m)
    assert {k: v["size"] for k, v in m["memories"].items()} == {"mem": 257, "second": 512}
    wr, = pins(m, "$memwr_v2")
    rd, = pins(m, "$memrd_v2")
    wr2, = pins(m, "$memwr_v2", "second")
    assert wr["ADDR"] == n["wa"] and wr["DATA"] == n["data"] and wr["CLK"] == n["a"]
    assert rd["ADDR"] == n["ra"] and wr2["ADDR"] == n["wb"] and wr2["CLK"] == n["b"]
    assert wr["EN"] == wr2["EN"] == ["1"] * 4 and rd["DATA"] == wr2["DATA"]


def check_dual():
    m = netlist(dual())
    n = wires(m)
    assert m["memories"]["mem"]["size"] == 512
    for port in ("a", "b"):
        wr, = [c for c in pins(m, "$memwr_v2") if c["CLK"] == n[port]]
        rd, = [c for c in pins(m, "$memrd_v2") if c["ADDR"] == n["w" + port]]
        ff, = [c for c in pins(m, "$dff") if c["CLK"] == n[port]]
        assert wr["ADDR"] == rd["ADDR"] and wr["DATA"] == n["d" + port] and wr["EN"] == ["1"] * 4
        assert rd["DATA"] == ff["D"] and ff["Q"] == n["q" + port]


def check_split(depth, lo, fixed, text):
    m = netlist(text)
    assert m["memories"]["mem"]["size"] == depth
    n = wires(m)
    src, = [c for c in pins(m, "$dff") if c["Q"] == n["r"]]
    dest, = [c for c in pins(m, "$dff") if c["Q"] == n["q"]]
    assert src["D"] == n["data"] and src["CLK"] == n["c"] and dest["CLK"] == n["b"]
    rd, = pins(m, "$memrd_v2")
    if fixed:
        assert int("".join(reversed(rd["ADDR"])), 2) == depth // 2
    else:
        assert rd["ADDR"] == n["idx"]
    assert rd["DATA"][lo:lo + 4] == dest["D"]
    for start, clock in ((0, "a"), (4, "b")):
        wr, = [c for c in pins(m, "$memwr_v2") if c["CLK"] == n[clock]]
        active = [i for i, bit in enumerate(wr["EN"]) if bit == "1"]
        assert set(wr["EN"]) == {"0", "1"} and active == list(range(start, start + 4))
        assert wr["ADDR"] == n["w" + clock] and all(wr["DATA"][i] == src["Q"][i] for i in active)
        cross = wr["CLK"] != dest["CLK"] and any(rd["DATA"][i] in dest["D"] for i in active)
        assert cross == (start == 0 and lo < 4)


def check_join(depth, bit, capture, text):
    m = netlist(text)
    n = wires(m)
    assert m["memories"]["mem"]["size"] == depth
    ff = {tuple(c["Q"]): c for c in pins(m, "$dff")}
    for driver, receiver, clock in (("d", "s1", "a"), ("e", "s2", "a"), ("s1", "a1", "b"),
                                    ("a1", "a2", "b"), ("s2", "b1", "b"), ("b1", "b2", "b")):
        reg = ff[tuple(n[receiver])]
        assert reg["D"] == n[driver] and reg["CLK"] == n[clock]
    data = {}
    for wr in pins(m, "$memwr_v2"):
        assert wr["ADDR"] == n["wa"] and wr["CLK"] == n["b"]
        for i, enabled in enumerate(wr["EN"]):
            if enabled == "1":
                assert i not in data
                data[i] = wr["DATA"][i]
    assert data == {0: "0", 1: "0", 2: "0", 3: n["a2"][0]}
    rd, = pins(m, "$memrd_v2")
    assert rd["ADDR"] == n["idx"]
    if capture:
        stage = ff[tuple(n["word"])]
        assert stage["D"] == rd["DATA"] and stage["CLK"] == n["b"]
    word = n["word"] if capture else rd["DATA"]
    xor, = pins(m, "$xor")
    assert xor["Y"] == ff[tuple(n["y"])]["D"] and xor["B"] == n["b2"]
    assert xor["A"] == [word[bit]]
    assert (data[word.index(xor["A"][0])] == n["a2"][0]) == (bit == 3)


def check_bank(lanes, shared):
    m = netlist(fixed_bank(lanes, shared))
    n = wires(m)
    src, = pins(m, "$dff")
    dest, = pins(m, "$aldff") + pins(m, "$adff")
    assert src["CLK"] == n["a"] and src["D"] == n["d"] and src["Q"] == n["payload"]
    assert dest["CLK"] == n["b"] and dest["Q"] == n["q"]
    assert dest.get("ALOAD", dest.get("ARST")) == n["rst_n"]
    for i, enable in enumerate(n["enable"]):
        mux, = [p for p in pins(m, "$mux") if p["S"] == [enable]]
        dest_bits = slice(8 * i, 8 * (i + 1))
        assert mux["Y"] == dest["D"][dest_bits] and mux["A"] == dest["Q"][dest_bits]
        assert mux["B"] == (src["Q"] if shared else src["Q"][dest_bits])


def check_window(depth, width, starts, text, *, masked=False):
    m = netlist(text)
    n = wires(m)
    assert m["memories"]["mem"]["size"] == depth
    ff = {tuple(c["Q"]): c for c in pins(m, "$dff")}
    for inp, reg in (("idx", "row"), ("s", "sel")):
        stage = ff[tuple(n[reg])]
        assert stage["CLK"] == n["c"] and stage["D"] == n[inp]
    wr, = pins(m, "$memwr_v2")
    rd, = pins(m, "$memrd_v2")
    assert wr["CLK"] == n["a"] and wr["DATA"] == n["data"] and wr["EN"] == ["1"] * 8
    assert rd["ADDR"] == (["0", *n["row"][1:]] if masked else n["row"])
    mux, = pins(m, "$shiftx") + pins(m, "$bmux")
    assert mux["Y"] == ff[tuple(n["q"])]["D"] and ff[tuple(n["q"])]["CLK"] == n["b"]
    # Downward selects may have leading padding before the first data bit.
    address = mux.get("B", mux.get("S"))
    for choice, first in enumerate(starts):
        start = sum((choice if v == n["sel"][0] else int(v)) << i for i, v in enumerate(address))
        assert mux["A"][start:start + width] == rd["DATA"][first:first + width]


def check_reset():
    m = netlist(reset())
    n = wires(m)
    # Slang turns an asynchronously cleared RAM into per-row flops.
    memory = pins(m, "$aldff") + pins(m, "$adff")
    assert len(memory) == 257 and len(n["mem"]) == 1028
    assert sorted(i for reg in memory for i in reg["Q"]) == sorted(n["mem"])
    for reg in memory:
        assert reg["CLK"] == n["clk"] and reg.get("ALOAD", reg.get("ARST")) == n["rst_n"]
    ff, = pins(m, "$dff")
    mux, = pins(m, "$bmux")
    assert ff["CLK"] == n["clk"] and ff["Q"] == n["q"]
    words = [mux["A"][i:i + 4] for i in range(0, len(mux["A"]), 4)]
    live = [word for word in words if word != ["x"] * 4]
    assert sorted(live) == sorted(reg["Q"] for reg in memory)
    # Follow the valid arm of any out-of-range address guards.
    data = mux["Y"]
    while data[1:3] != ff["D"]:
        gate, = [g for g in pins(m, "$mux") if g["B"] == data and g["A"] == ["x"] * 4]
        data = gate["Y"]


if __name__ == "__main__":
    check_copy()
    check_dual()
    check_reset()
    for size, column, constant, _, _, design in split_cases():
        check_split(size, column, constant, design)
    for size, column, stage_ff, design in split_joins():
        check_join(size, column, stage_ff, design)
    for mask in (False, True):
        for size, _, bits, offsets, design in windows(masked=mask):
            check_window(size, bits, offsets, design, masked=mask)
    for count in (2, 4, 16):
        for shared_source in (False, True):
            check_bank(count, shared_source)
    print("Checked six fixed-address register banks")
    print("Checked 24 packed selections under a variable RAM address and 16 under a masked address")
    print("Checked 12 split writer joins with and without a registered read")
    print("Checked 72 split writes with fixed or dynamic reads")
    print("Checked two independent addresses, both dual-port receivers and 257 reset rows")
