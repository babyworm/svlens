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
    print("Checked two independent addresses, both dual-port receivers and 257 reset rows")
