"""Projection pressure with many independent selectors and shared mux arms."""

from check_wide import read_pins

FANOUT = ("fanout", "fork_fanout", "alternating", "gaps")
FORKS = ("forks", "fork_fanout")


def groups(n):
    for i in range((n + 63) // 64):
        yield i, min(64, n - 64 * i)


def columns(width):
    # Leave a hole in each bus, including at the first direct data tap.
    return [j + (j >= width // 2) for j in range(width)]


def data_input(mode, j):
    return mode == "data" or (mode == "mixed" and j % 2 == 0)


def design(n, layout, mode="control"):
    outputs = {
        "repeat": "{d2, d2}",
        "tap": "{a0[32], d2, a0[0]}",
        "aliases": "{d1, d2}",
        "forks": "{d2, d2}",
        "fanout": "{d2, d2, d2, d2, d2, d2, d2, d2}",
        "alternating": "{d1, d2, d1, d2, d1, d2, d1, d2}",
        "gaps": "{d2, d2, 1'b0, d1, d1, 1'b0, d2, d2}",
    }
    outputs["fork_fanout"] = outputs["fanout"]
    last = 66 * len(list(groups(n))) - 1
    hi = 7 if layout in FANOUT else 2 if layout == "tap" else 1
    declarations, loads, muxes, terms = [], [], [], []
    for i, width in groups(n):
        declarations.append(f"    logic [{width + 1}:0] a{i};")
        loads.append(f"        a{i} <= x[{66 * i} +: {width + 2}];")
        wires = []
        for j, bit in enumerate(columns(width)):
            wire = f"s{i}_{j}"
            sel, data = f"a{i}[{bit}]", "l"
            if data_input(mode, j):
                sel, data = data, sel
            muxes.append(f"    wire {wire} = {sel} ? {data} : r;")
            wires.append(wire)
        muxes.append(f"    wire t{i} = ^{{{', '.join(wires)}}};")
        terms.append(f"t{i}")
    return "\n".join(
        [
            f"module top(input logic src_clk, dst_clk, u, v, input logic [{last}:0] x, output logic [{hi}:0] q);",
            "    logic l, r;",
            *declarations,
            "    always_ff @(posedge src_clk) begin",
            "        l <= u; r <= v;",
            *loads,
            "    end",
            *muxes,
            f"    wire d = ^{{{', '.join(terms)}}};",
            *(
                [
                    "    wire first = d;",
                    "    wire second = d & l;",
                    "    wire d1 = first | second;",
                ]
                if layout in FORKS
                else ["    wire d1 = d;"]
            ),
            "    wire d2 = d1;",
            f"    always_ff @(posedge dst_clk) q <= {outputs[layout]};",
            "endmodule",
            "",
        ]
    )


def labels(n, layout, mode="control"):
    """Each source bit, capture bit and role follows from the mux wiring."""
    for dst in [1] if layout == "tap" else range(8 if layout in FANOUT else 2):
        if layout == "gaps" and dst in (2, 5):
            continue
        for i, width in groups(n):
            for j, bit in enumerate(columns(width)):
                yield f"a{i}", bit, dst, "data" if data_input(mode, j) else "control"
        yield "r", 0, dst, "data"
        if mode != "data" or layout in FORKS:
            yield "l", 0, dst, "data"
        if mode != "control":
            yield "l", 0, dst, "control"
    if layout == "tap":
        yield "a0", 0, 0, "data"
        yield "a0", 32, 2, "data"


def check(n, layout, mode="control"):
    wires, ffs, cells = read_pins(design(n, layout, mode))

    def d(name, clock="src_clk"):
        flop = ffs[tuple(wires[name])]
        assert flop["CLK"] == wires[clock]
        return flop["D"]

    mux = {
        p["Y"][0]: p
        for c in cells.values()
        if c["type"] == "$mux"
        for p in [c["connections"]]
    }
    parity = {
        p["Y"][0]: p["A"]
        for c in cells.values()
        if c["type"] == "$reduce_xor"
        for p in [c["connections"]]
    }
    assert d("l") == wires["u"] and d("r") == wires["v"]
    assert wires["d1"] == wires["d2"]
    if layout in FORKS:
        gates = {c["type"]: c["connections"] for c in cells.values()}
        for kind, a, b, y in (("$and", "d", "l", "second"), ("$or", "first", "second", "d1")):
            gate = gates[kind]
            assert gate["A"] == wires[a] and gate["B"] == wires[b] and gate["Y"] == wires[y]
        assert wires["first"] == wires["d"]
    else:
        assert wires["d1"] == wires["d"]
    capture = d("q", "dst_clk")
    if layout == "tap":
        assert capture == [wires["a0"][0], wires["d"][0], wires["a0"][32]]
    elif layout == "gaps":
        pin = wires["d"][0]
        assert capture == [pin, pin, "0", pin, pin, "0", pin, pin]
    else:
        assert capture == wires["d2"] * (8 if layout in FANOUT else 2)
    assert sorted(parity[wires["d"][0]]) == sorted(
        wires[f"t{i}"][0] for i, _ in groups(n)
    )
    for i, width in groups(n):
        assert d(f"a{i}") == wires["x"][66 * i : 66 * i + width + 2]
        term = wires[f"t{i}"]
        leaves = [wires[f"s{i}_{j}"][0] for j in range(width)]
        assert sorted(parity.get(term[0], term)) == sorted(leaves)
        for j, (bit, wire) in enumerate(zip(columns(width), leaves, strict=True)):
            gate = mux[wire]
            pin = [wires[f"a{i}"][bit]]
            assert gate["A"] == wires["r"]
            if data_input(mode, j):
                assert gate["S"] == wires["l"] and gate["B"] == pin
            else:
                assert gate["S"] == pin and gate["B"] == wires["l"]
    return sum(1 for _ in labels(n, layout, mode))


DATA_CASES = (
    (5000, "tap", "data"),
    (8193, "aliases", "mixed"),
    (5000, "forks", "data"),
    (4097, "fanout", "data"),
    (4097, "fork_fanout", "data"),
    (5500, "gaps", "mixed"),
    (4097, "alternating", "data"),
)


if __name__ == "__main__":
    for n, layout, mode in DATA_CASES:
        print(layout, n, mode, check(n, layout, mode), "pin roles", flush=True)
    for n in (5000, 8193, 17500):
        print("forks", n, check(n, "forks"), "pin roles", flush=True)
    for layout in ("repeat", "tap", "aliases"):
        for n in (4094, 4095, 5000, 8193, 17500, 19456, 24577, 32768):
            print(layout, n, check(n, layout), "pin roles", flush=True)
