"""Validate dynamic bus selectors and every data/guard result independently."""

import subprocess
import tempfile
from pathlib import Path

from check_wide import read_pins

# Each word goes from high to low. The independent bench below works from bit zero.
WORDS = {
    "scalar": "{src, tag, src, tag}",
    "reduced": "{(&src), tag, (|src), tag}",
    "mixed": "{src[2], src[0], src[2], src[1]}",
    "sliced": "{(&src[2]), (|src[0]), (&src[2]), (^src[1])}",
}


def cases():
    for form, word in WORDS.items():
        width = 1 if form == "scalar" else 3
        for n in (31, 32, 33):
            rtl = f"""module top(input logic src_clk, dst_clk, tag_in, input logic [{width-1}:0] din,
           input logic [12:0] pick, output logic seen, guarded, output logic [{128*n}:0] wide);
    logic [{width-1}:0] src;
    logic tag;
    always_ff @(posedge src_clk) begin
        src <= din;
        tag <= tag_in;
    end
    wire [127:0] row = {{32{{{word}}}}};
    wire [{128*n}:0] bus = {{{{{n}{{row}}}}, tag}};
    always_ff @(posedge dst_clk) begin
        wide <= bus;
        seen <= bus[pick];
        guarded <= bus[pick] ? 1'b1 : 1'b0;
    end
endmodule
"""
            yield form, width, n, rtl


def verify_pins(rtl, width, n):
    wires, ffs, cells = read_pins(rtl)
    for src, pin in (("src", "din"), ("tag", "tag_in")):
        ff = ffs[tuple(wires[src])]
        assert ff["CLK"] == wires["src_clk"] and ff["D"] == wires[pin]
    for dst in ("wide", "seen", "guarded"):
        assert ffs[tuple(wires[dst])]["CLK"] == wires["dst_clk"]
    drivers = {tuple(c["connections"]["Y"]): c for c in cells.values() if "Y" in c["connections"]}
    assert len(wires["src"]) == width
    assert len(wires["bus"]) == 128*n + 1 < 2**len(wires["pick"])
    assert ffs[tuple(wires["wide"])]["D"] == wires["bus"]
    found = set()
    for bit in set(wires["bus"]):
        if bit in wires["src"] + wires["tag"]:
            found.add(bit)
        else:
            gate = drivers[bit,]
            assert gate["type"] in ("$reduce_or", "$reduce_and", "$reduce_xor")
            found.update(gate["connections"]["A"])
    assert found == set(wires["src"] + wires["tag"])
    for dst in ("seen", "guarded"):
        value = drivers[tuple(ffs[tuple(wires[dst])]["D"])]
        if dst == "guarded":
            mux = value["connections"]
            assert value["type"] == "$mux" and mux["A"] == ["0"] and mux["B"] == ["1"]
            value = drivers[tuple(mux["S"])]
        assert value["type"] == "$shiftx"
        assert value["connections"]["A"] == wires["bus"]
        assert value["connections"]["B"] == wires["pick"]


def simulate(form, width, n, rtl, tmp):
    if form == "scalar":
        seq = ["tag_in", "din[0]"] * 2
    elif form == "reduced":
        seq = ["tag_in", "(|din)", "tag_in", "(&din)"]
    else:
        seq = ["din[1]", "din[2]", "din[0]", "din[2]"]
    tb = f"""module tb;
    logic src_clk=0, dst_clk=0, tag_in, expected;
    logic [{width-1}:0] din;
    logic [12:0] pick;
    wire seen, guarded;
    wire [{128*n}:0] wide;
    top dut(.*);
    initial begin
        for (int data=0; data<{1 << (width+1)}; ++data) begin
            {{tag_in,din}} = data;
            #1 src_clk=1; #1 src_clk=0;
            for (int lane=0; lane<={128*n}; ++lane) begin
                pick=lane;
                if (lane == 0) expected=tag_in;
                else case ((lane-1)%4)
                    0: expected={seq[0]};
                    1: expected={seq[1]};
                    2: expected={seq[2]};
                    3: expected={seq[3]};
                endcase
                #1 dst_clk=1; #1 dst_clk=0;
                if (wide[lane] !== expected || seen !== expected || guarded !== expected)
                    $fatal(1, "lane=%0d data=%0d expected=%b", lane, data, expected);
            end
        end
    end
endmodule
"""
    Path(tmp, "test.sv").write_text(rtl + tb)
    subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "test", "test.sv"], cwd=tmp, check=True, timeout=30)
    subprocess.run(["vvp", "test"], cwd=tmp, check=True, timeout=30)
    return (1 << (width+1)) * (128*n+1)


if __name__ == "__main__":
    total = 0
    with tempfile.TemporaryDirectory() as tmp:
        for form, width, n, rtl in cases():
            verify_pins(rtl, width, n)
            total += simulate(form, width, n, rtl, tmp)
    print(f"Verified {total} input and selector combinations including the two capture roles.")
