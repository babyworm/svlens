"""Enumerate legal row masks from the physical address pins of a Yosys memory."""

if __package__:
    from .check_ram_reads import netlist, pins, wires
else:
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


if __name__ == "__main__":
    count = 0
    for size, mask, constant, _, _, text in cases():
        verify(size, mask, constant, text)
        count += 1
    print(f"Checked {count} RAM address masks against Yosys memory and receiver pins")
