"""Paired two-stage receivers for full and partial writes into two four-bit words."""


def cases():
    """Yield name, standalone RTL and whether both first stages sample the same storage Q bit."""
    for layout, declaration, ascending in (
        ("packed", "[1:0][3:0] mem", False),
        ("ascending", "[0:1][0:3] mem", True),
        ("memory", "[3:0] mem [1:0]", False),
        ("unpacked_up", "[0:3] mem [0:1]", True),
    ):
        row, other = (1, 0) if ascending else (0, 1)
        low, high = (2, 1) if ascending else (1, 2)
        first = f"mem[{row}][{low}]"
        for shape, write in (
            ("partial", f"mem[idx][{high}:{low}] <= d"),
            ("scalar", f"mem[idx][{low}] <= d[0]"),
            ("full", "mem[idx] <= {1'b0, d, 1'b0}"),
        ):
            for pair, second in (
                ("same", first),
                ("rows", f"mem[{other}][{low}]"),
                ("lanes", f"mem[{row}][{high}]"),
            ):
                if shape == "scalar" and pair == "lanes":
                    continue
                rtl = f"""module top(input logic a, b, rst_n, i, e, input logic [1:0] data, output logic q0, q1);
    logic idx, en, ff0, ff1;
    logic [1:0] d;
    logic {declaration};
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) begin idx <= 0; en <= 0; d <= 0; end
        else begin idx <= i; en <= e; d <= data; end
    always_ff @(posedge a)
        if (en) {write};
    always_ff @(posedge b) begin
        ff0 <= {first};
        ff1 <= {second};
        q0 <= ff0;
        q1 <= ff1;
    end
endmodule
"""
                yield f"{layout}_{shape}_{pair}", rtl, pair == "same"
