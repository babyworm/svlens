"""Enumerate legal row masks from the physical address pins of a Yosys memory."""

from itertools import chain
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .check_port_writes import samples
    from .check_ram_reads import netlist, pins, wires
else:
    from check_port_writes import samples
    from check_ram_reads import netlist, pins, wires


def design(depth, expression, form, descending):
    msb = (depth - 1).bit_length() - 1
    bounds = f"{depth - 1}:0" if descending else f"0:{depth - 1}"
    route = {
        "net": f"wire [{msb}:0] masked = {expression};",
        "chain": f"wire [{msb}:0] first = {expression};\n    wire [{msb}:0] masked; assign masked = first;",
        "direct": "",
    }[form]
    address = expression if form == "direct" else "masked"
    return f"""module top(input logic a, b, input logic [{msb}:0] idx, wa,
           input logic [7:0] d, output logic [7:0] q);
    logic [7:0] mem [{bounds}];
    always_ff @(posedge a) mem[wa] <= d;
    {route}
    always_ff @(posedge b) q <= mem[{address}];
endmodule
"""


def cases():
    for expr, fixed, value in (("{idx[8:1],1'b0}", 1, 0), ("{idx[8:1],1'b1}", 1, 1),
                               ("idx[7:0]", 256, 0), ("{1'b1,idx[7:0]}", 256, 256),
                               ("{idx[8:5],1'b1,idx[3:0]}", 16, 16),
                               ("{idx[8:2],2'b10}", 3, 2), ("9'd37", 511, 37)):
        for form in ("direct", "net", "chain"):
            for descending in (False, True):
                yield 512, fixed, value, form, descending, design(512, expr, form, descending)

    # Each mask still leaves more than 256 candidate rows. Vary the
    # longest free run, its packed offset and the number of remaining groups.
    for depth, expr, fixed, value in (
        (1024, "{idx[9:1],1'b0}", 1, 0),
        (1024, "{idx[9:1],1'b1}", 1, 1),
        (1024, "idx[8:0]", 512, 0),
        (1024, "{1'b1,idx[8:0]}", 512, 512),
        (1024, "{idx[9:5],1'b1,idx[3:0]}", 16, 16),
        (2048, "{idx[10:2],2'b10}", 3, 2),
        (2048, "{idx[10:8],1'b1,idx[6:4],1'b0,idx[2:0]}", 136, 128),
        (4096, "{idx[11:7],1'b0,idx[5:0]}", 64, 0),
    ):
        for form in ("direct", "net", "chain"):
            for descending in (False, True):
                yield depth, fixed, value, form, descending, design(depth, expr, form, descending)


def layered():
    # Two different constants must survive the intermediate packed select.
    for depth in (512, 1024, 2048, 65536):
        width = (depth - 1).bit_length()
        hi, mid = width - 1, width // 2

        def tie(bus, bit, value, hi=hi):
            upper = f"{bus}[{hi}:{bit + 1}], " if bit < hi else ""
            lower = f", {bus}[{bit - 1}:0]" if bit else ""
            return f"{{{upper}1'b{value}{lower}}}"

        for one, zero in ((hi, 0), (hi, mid), (mid, 0)):
            for first, last in ((one, zero), (zero, one)):
                for descending in (False, True):
                    first_addr = tie("idx", first, int(one == first))
                    final_addr = tie("first", last, int(one == last))
                    rtl = design(depth, first_addr, "chain", descending)
                    rtl = rtl.replace("masked = first;", f"masked = {final_addr};")
                    yield depth, (1 << one) | (1 << zero), 1 << one, first, descending, rtl


def rows(depth, fixed, value):
    return {i for i in range(depth) if i & fixed == value}


def verify(depth, fixed, value, rtl):
    m = netlist(rtl)
    assert m["memories"]["mem"]["size"] == depth
    n = wires(m)
    wr, = pins(m, "$memwr_v2")
    rd, = pins(m, "$memrd_v2")
    ff, = pins(m, "$dff")
    assert wr["CLK"] == n["a"] and wr["ADDR"] == n["wa"] and wr["DATA"] == n["d"]
    assert wr["EN"] == ["1"] * 8
    assert rd["DATA"] == ff["D"] and ff["CLK"] == n["b"] and ff["Q"] == n["q"]
    # All bus bits are independent inputs. Only constant pins constrain a row.
    free = [bit for bit in rd["ADDR"] if type(bit) is int]
    assert len(free) == len(set(free)) and set(free) <= set(n["idx"])
    reachable = {0}
    for pos, bit in enumerate(rd["ADDR"]):
        values = (0, 1) if type(bit) is int else (int(bit),)
        reachable = {prefix | (v << pos) for prefix in reachable for v in values}
    assert reachable == rows(depth, fixed, value)


def fixed_writers():
    # Only the four initialized words can be selected. The other rows
    # vary the declaration depth without changing the reference function.
    for depth in (4, 512, 1024, 65536):
        bits = (depth - 1).bit_length()
        for descending in (False, True):
            bounds = f"{depth - 1}:0" if descending else f"0:{depth - 1}"
            for odd in (0, 1):
                padding = f"{bits - 2}'d0," if bits > 2 else ""
                address = f"{{{padding}idx, 1'b{odd}}}"
                chain = ""
                for select, source in ((address, ""), ("masked", address), ("forwarded", "masked"),
                                       ("split", f"{{{padding}masked[1], masked[0]}}"),
                                       ("gathered", f"{{{padding}ascending[{bits - 2}], ascending[{bits - 1}]}}")):
                    if select == "gathered":
                        chain += f"    wire [0:{bits - 1}] ascending = masked;\n"
                    if source:
                        chain += f"    wire [{bits - 1}:0] {select} = {source};\n"
                    rtl = f"""module top(input logic a, b, idx, input logic [3:0] d, output logic q);
    logic mem [{bounds}];
    always @(posedge a) mem[1] <= d[1];
    always @(posedge a) mem[3] <= d[3];
    always @(posedge b) mem[0] <= d[0];
    always @(posedge b) mem[2] <= d[2];
{chain}    always @(posedge b) q <= mem[{select}];
endmodule
"""
                    yield depth, descending, odd, select, rtl


def verify_fixed(tmp, depth, odd, rtl):
    m = netlist(rtl)
    n = wires(m)
    rd, = pins(m, "$memrd_v2")
    ff, = pins(m, "$dff")
    assert m["memories"]["mem"]["size"] == depth
    assert rd["ADDR"] == [str(odd), *n["idx"]] + ["0"] * ((depth - 1).bit_length() - 2)
    assert ff["D"] == rd["DATA"] and ff["Q"] == n["q"] and ff["CLK"] == n["b"]
    written = set()
    for port in pins(m, "$memwr_v2"):
        row = int("".join(reversed(port["ADDR"])), 2)
        assert port["EN"] == ["1"] and port["CLK"] == n["a" if row & 1 else "b"]
        assert port["DATA"] == [n["d"][row]]
        written.add(row)
    assert written == set(range(4))

    bench = """module tb;
    logic a = 0, b = 0, idx;
    logic [3:0] d;
    wire q;
    top dut(a, b, idx, d, q);
    initial begin
        for (int i=0; i<32; i++) begin
            {idx,d} = i[4:0];
            #1 a=1; #1 a=0;
            repeat (2) begin #1 b=1; #1 b=0; end
            $display("%b", q);
        end
    end
endmodule
"""
    actual = samples(tmp, rtl, bench)
    assert actual == [i >> (2 * (i >> 4) + odd) & 1 for i in range(32)]


if __name__ == "__main__":
    count = 0
    for size, mask, constant, _, _, text in chain(cases(), layered()):
        verify(size, mask, constant, text)
        count += 1
    print(f"Checked {count} RAM address masks against Yosys memory and receiver pins")
    with TemporaryDirectory() as folder:
        count = 0
        for size, _, parity, _, text in fixed_writers():
            verify_fixed(Path(folder), size, parity, text)
            count += 1
    print(f"Checked {count} fixed writer designs with Yosys and {count * 32} Icarus samples")
