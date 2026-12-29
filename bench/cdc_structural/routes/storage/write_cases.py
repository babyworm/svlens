"""Two-word writes. The rightmost word in the declaration has offset zero."""


def design(declaration, flat, word, *, target="mem[idx]", guard="en"):
    return f"""module top(input logic a, rst_n, i, e, s, input logic [2:0] data, output logic [7:0] flat);
    logic idx, en, sel;
    logic [2:0] d;
    logic {declaration};
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) begin idx <= 0; en <= 0; sel <= 0; d <= 0; end
        else begin idx <= i; en <= e; sel <= s; d <= data; end
    always_ff @(posedge a) if ({guard}) {target} <= {word};
    assign flat = {flat};
endmodule
"""


def cases():
    for layout, declaration, flat in (
            ("packed", "[1:0][3:0] mem", "mem"),
            ("ascending", "[0:1][0:3] mem", "mem"),
            ("memory", "[3:0] mem [1:0]", "{mem[1], mem[0]}"),
            ("unpacked_up", "[0:3] mem [0:1]", "{mem[0], mem[1]}")):
        for name, word, data, select in (
                ("low", "{d, 1'b0}", ((0, 1), (1, 2), (2, 3)), ()),
                ("high", "{1'b1, d}", ((0, 0), (1, 1), (2, 2)), ()),
                ("mux", "{sel ? d : 3'b000, 1'b0}", ((0, 1), (1, 2), (2, 3)), (1, 2, 3)),
                ("split", "{sel ? d[0] : d[2], d[1], 1'b0, d[0]}",
                 ((0, 3), (2, 3), (1, 2), (0, 0)), (3,))):
            pins = {
                "d": {(i, j + offset, "data") for i, j in data for offset in (0, 4)},
                "idx": {(0, j, "control") for j in range(8)},
                "en": {(0, j, "control") for j in range(8)},
                "sel": {(0, j + offset, "control") for j in select for offset in (0, 4)},
            }
            yield f"{layout}_{name}", design(declaration, flat, word), pins


def separate_sources(rtl):
    """Expose each d bit on its own reset FF so every source interval is unambiguous."""
    return rtl.replace("logic [2:0] d;", "logic d2, d1, d0; wire [2:0] d = {d2,d1,d0};").replace(
        "d <= 0;", "d0 <= 0; d1 <= 0; d2 <= 0;").replace(
        "d <= data;", "d0 <= data[0]; d1 <= data[1]; d2 <= data[2];")
