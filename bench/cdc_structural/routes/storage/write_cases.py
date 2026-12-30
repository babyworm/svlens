"""Indexed writes. The rightmost element in the declaration has offset zero."""


def storage(declaration, flat, update):
    return f"""module top(input logic a, rst_n, i, e, s, input logic [2:0] data, output logic [7:0] flat);
    logic idx, en, sel;
    logic [2:0] d;
    logic {declaration};
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) begin idx <= 0; en <= 0; sel <= 0; d <= 0; end
        else begin idx <= i; en <= e; sel <= s; d <= data; end
    always_ff @(posedge a) {update}
    assign flat = {flat};
endmodule
"""


def design(declaration, flat, word, *, target="mem[idx]", guard="en"):
    return storage(declaration, flat, f"if ({guard}) {target} <= {word};")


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


def masked_writes():
    """An addressed RAM can write one or more fixed columns in a mask loop."""
    for ascending, dim, flat in (
        (False, "[1:0]", "{mem[1], mem[0]}"),
        (True, "[0:1]", "{mem[0], mem[1]}"),
    ):
        for width, mask in ((4, "en"), (2, "{sel, en}"), (1, "{sel, en, sel, en}")):
            n = 4 // width
            for reverse in ((False,) if n == 1 else (False, True)):
                source = f"({n - 1} - k)" if reverse else "k"
                update = f"""begin
        for (int k = 0; k < {n}; k = k + 1)
            if (wm[k]) mem[idx][k*{width} +: {width}] <= word[{source}*{width} +: {width}];
    end"""
                rtl = storage(f"[3:0] mem {dim}", flat, update).replace(
                    "    always_ff @(posedge a) ",
                    f"    wire [3:0] word = {{1'b0, d}};\n    wire [{n-1}:0] wm = {mask};\n    always_ff @(posedge a) ",
                )
                pins = {"d": set(), "idx": set(), "en": set(), "sel": set()}
                for dst in range(8):
                    group, lane = divmod(dst % 4, width)
                    src = (n - 1 - group if reverse else group) * width + lane
                    if src < 3:
                        pins["d"].add((src, dst, "data"))
                    pins["idx"].add((0, dst, "control"))
                    pins["sel" if group % 2 else "en"].add((0, dst, "control"))
                yield f"mask_{width}_{int(ascending)}_{int(reverse)}", rtl, pins


def shared_controls():
    """One launch can guard a write and also select part of its data."""
    for width in (1, 2, 4):
        n = 4 // width
        rtl = storage("[3:0] mem [1:0]", "{mem[1], mem[0]}", f"""begin
        for (int k = 0; k < {n}; k++)
            if (g) mem[idx][k*{width} +: {width}] <= word[k*{width} +: {width}];
    end""").replace(
            "    always_ff @(posedge a) ",
            """    wire g = en | sel;
    wire [3:0] word = {1'b0, d[2], en ? d[1] : d[0], d[0]};
    always_ff @(posedge a) """,
        )
        pins = {src: {(0, j, "control") for j in range(8)} for src in ("idx", "en", "sel")}
        pins["d"] = {(i, base + j, "data") for i, j in ((2, 2), (1, 1), (0, 1), (0, 0)) for base in (0, 4)}
        yield f"shared_{width}", rtl, pins


def column_writes():
    """One fixed index bit separates the two mutually exclusive data paths."""
    for dim, ascending in (("[7:0]", False), ("[0:7]", True)):
        for place in range(3):
            targets = []
            for bit in (0, 1):
                index = ["idx", "sel"]
                index.insert(2 - place, f"1'b{bit}")
                targets.append("mem[{" + ", ".join(index) + "}]")
            update = f"""begin
        if (en) {targets[0]} <= d[0];
        if (!en) {targets[1]} <= d[1];
    end"""
            data = {(((7 - j if ascending else j) >> place) & 1, j, "data") for j in range(8)}
            pins = {key: {(0, j, "control") for j in range(8)} for key in ("idx", "en", "sel")}
            pins["d"] = data
            name = f"columns_{'up' if ascending else 'down'}_{place}"
            yield name, storage(dim + " mem", "mem", update), pins


def separate_sources(rtl):
    """Expose each d bit on its own reset FF so every source interval is unambiguous."""
    return rtl.replace("logic [2:0] d;", "logic d2, d1, d0; wire [2:0] d = {d2,d1,d0};").replace(
        "d <= 0;", "d0 <= 0; d1 <= 0; d2 <= 0;").replace(
        "d <= data;", "d0 <= data[0]; d1 <= data[1]; d2 <= data[2];")
