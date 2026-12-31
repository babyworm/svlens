"""Small data and select inputs beside a heavily repeated two-bit operand."""

from check_wide import read_pins

WIDTHS = {"a": 3, "c": 5, "z": 17}


def copies(count):
    rows, tail = divmod(count, 64)
    if rows:
        yield "{" + str(rows) + "{row}}"
    if tail:
        yield "{" + str(tail) + "{payload}}"


def cases():
    # Reverse each operand so adjacent source bits do not merge into a single copy.
    order = [(k, i) for i in range(16, -1, -1) for k, n in WIDTHS.items() if i < n]
    for kind in ("data", "control", "mixed"):
        fields = []
        for k, i in order:
            if kind == "data":
                fields.append(((k, i),))
            else:
                yes = (k, (i + 1) % WIDTHS[k]) if kind == "mixed" else ("payload", 1)
                fields.append(((k, i), yes, ("payload", 0)))
        terms = []
        for field in reversed(fields):
            bits = [f"{k}[{i}]" for k, i in field]
            terms.append(bits[0] if len(bits) == 1 else f"({bits[0]} ? {bits[1]} : {bits[2]})")
        count = sum(map(len, fields))
        pair = [(("payload", 0),), (("payload", 1),)]
        for total in (4096, 4097, 4096 + count, 8193):
            n = total - count
            for position, lo in (("low", 0), ("high", n), ("middle", n // 2)):
                pins = pair * lo + fields + pair * (n - lo)
                bus = ", ".join((*copies(n - lo), *terms, *copies(lo)))
                msb = len(pins) - 1
                rtl = f"""module top(input logic src_clk, dst_clk, input logic [26:0] din,
           output logic [{msb}:0] q, replay);
    logic [2:0] a;
    logic [4:0] c;
    logic [16:0] z;
    logic [1:0] payload;
    always_ff @(posedge src_clk) begin
        a <= din[2:0];
        c <= din[7:3];
        z <= din[24:8];
        payload <= din[26:25];
    end
    wire [127:0] row = {{64{{payload}}}};
    wire [{msb}:0] packed_bus = {{{bus}}};
    wire [{msb}:0] alias_bus = packed_bus;
    always_ff @(posedge dst_clk) begin
        q <= packed_bus;
        replay <= alias_bus;
    end
endmodule
"""
                yield f"{kind}_{position}_{total}", rtl, pins


def labels(pins):
    result = {k: set() for k in (*WIDTHS, "payload")}
    for j, field in enumerate(pins):
        for pos, (k, i) in enumerate(field):
            role = "control" if pos == 0 and len(field) > 1 else "data"
            result[k].add((i, j, role))
    return result


def verify(rtl, pins):
    wires, flops, cells = read_pins(rtl)
    muxes = {c["connections"]["Y"][0]: c["connections"] for c in cells.values() if c["type"] == "$mux"}
    for k, lo, hi in (("a", 0, 3), ("c", 3, 8), ("z", 8, 25), ("payload", 25, 27)):
        ff = flops[tuple(wires[k])]
        if ff["CLK"] != wires["src_clk"] or ff["D"] != wires["din"][lo:hi]:
            raise ValueError(f"Unexpected launch at {k}")
    for q in ("q", "replay"):
        ff = flops[tuple(wires[q])]
        if ff["CLK"] != wires["dst_clk"]:
            raise ValueError(f"Unexpected clock at {q}")
        for j, (d, field) in enumerate(zip(ff["D"], pins, strict=True)):
            actual = [d] if d not in muxes else [muxes[d][op][0] for op in ("S", "B", "A")]
            if actual != [wires[k][i] for k, i in field]:
                raise ValueError(f"Unexpected data or select at {q}[{j}]")
    return 2 * len(pins)


if __name__ == "__main__":
    print("Checked D pins:", sum(verify(rtl, pins) for _, rtl, pins in cases()))
