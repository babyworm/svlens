"""Confirm selected extension lanes against raw D and clock pins in Yosys."""

from check_wide import read_pins


def extensions():
    for bounds in ("[2:0]", "[0:2]"):
        for decl, rhs, signed in (("signed", "word", True), ("", "$signed(word)", True),
                                  ("signed", "$unsigned(word)", False), ("", "word", False)):
            rtl = f"""module top(input logic a, b, input logic {bounds} d,
           output logic hi, output logic [2:0] pad, output logic lo);
    logic {decl} {bounds} word;
    always_ff @(posedge a) word <= d;
    wire [7:0] widened = {rhs};
    always_ff @(posedge b) begin
        hi <= widened[7];
        pad <= widened[6:4];
        lo <= widened[0];
    end
endmodule
"""
            yield (bounds, decl, rhs), rtl, signed


def verify():
    for key, rtl, signed in extensions():
        wires, flops, _ = read_pins(rtl)
        launch = flops[tuple(wires["word"])]
        assert launch["D"] == wires["d"] and launch["CLK"] == wires["a"], key
        sign = wires["word"][2] if signed else "0"
        for name, value in (("hi", [sign]), ("pad", [sign] * 3), ("lo", wires["word"][:1])):
            receiver = flops[tuple(wires[name])]
            assert receiver["D"] == value and receiver["CLK"] == wires["b"], (key, name)
        print(key, "sign bit" if signed else "constant zero")


if __name__ == "__main__":
    verify()
