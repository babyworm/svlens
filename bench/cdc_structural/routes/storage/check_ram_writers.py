"""Check which RAM writer can reach a capture using the physical address pins."""

from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .check_port_writes import samples
    from .check_ram_reads import netlist, pins, wires
else:
    from check_port_writes import samples
    from check_ram_reads import netlist, pins, wires


def cases():
    for depth, bit in ((512, 0), (1024, 0), (1024, 4), (65536, 15)):
        msb = depth.bit_length() - 2

        def masked(name, value, msb=msb, bit=bit):
            upper = f"{name}[{msb}:{bit + 1}], " if bit < msb else ""
            lower = f", {name}[{bit - 1}:0]" if bit else ""
            return f"{{{upper}1'b{value}{lower}}}"

        for descending, dynamic, alias, high in product((False, True), repeat=4):
            shape = f"{depth - 1}:0" if descending else f"0:{depth - 1}"
            address = masked("idx", int(high))
            wire = f"wire [{msb}:0] address = {address};" if alias else ""
            write = masked("wa", 1) if dynamic else str(1 << bit)
            rtl = f"""module top(input logic a,b,d,e, input logic [{msb}:0] idx,wa,wb, output logic q);
    logic [3:0] mem [{shape}];
    {wire}
    always @(posedge a) mem[{write}] <= {{d,3'b000}};
    always @(posedge b) mem[{masked("wb", 0)}] <= {{e,3'b000}};
    always_ff @(posedge b) q <= mem[{"address" if alias else address}][3];
endmodule
"""
            yield depth, bit, descending, dynamic, alias, high, rtl


def verify(folder, depth, bit, dynamic, high, rtl):
    m = netlist(rtl)
    n = wires(m)
    rd, = pins(m, "$memrd_v2")
    ff, = pins(m, "$dff")
    assert m["memories"]["mem"]["size"] == depth
    assert ff["D"] == rd["DATA"][3:] and ff["Q"] == n["q"] and ff["CLK"] == n["b"]

    def address(name, value):
        result = n[name].copy()
        result[bit] = str(int(value))
        return result

    assert rd["ADDR"] == address("idx", high)
    ports = pins(m, "$memwr_v2")
    assert len(ports) == 2
    for clk, data, value in (("a", "d", 1), ("b", "e", 0)):
        wr, = [p for p in ports if p["CLK"] == n[clk]]
        assert wr["DATA"] == ["0"] * 3 + n[data] and wr["EN"] == ["1"] * 4
        if clk == "a" and not dynamic:
            assert int("".join(reversed(wr["ADDR"])), 2) == 1 << bit
        else:
            assert wr["ADDR"] == address("w" + clk, value)

    # Set the other address bits to zero so the fixed writer also has a witness.
    bench = f"""module tb;
    logic a = 0, b = 0, d, e;
    wire q;
    wire [{depth.bit_length() - 2}:0] z = '0;
    top dut(a,b,d,e,z,z,z,q);
    initial begin
        for (int i=0; i<4; i++) begin
            {{d,e}} = i[1:0];
            #1 a=1; #1 a=0;
            repeat (2) begin #1 b=1; #1 b=0; end
            $display("%b", q);
        end
    end
endmodule
"""
    assert samples(folder, rtl, bench) == [i >> int(high) & 1 for i in range(4)]


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        count = 0
        for size, position, _, variable, _, one, text in cases():
            verify(Path(tmp), size, position, variable, one, text)
            count += 1
        print(f"Checked {count} disjoint writer designs with Yosys and {count * 4} Icarus samples")
