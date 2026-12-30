"""Projection pressure with many independent selectors and shared mux arms."""

from check_wide import read_pins


def groups(n):
    for i in range((n + 63) // 64):
        yield i, min(64, n - 64 * i)


def columns(width):
    # Leave a hole in each bus, including at the first direct data tap.
    return [j + (j >= width // 2) for j in range(width)]


def design(n, layout):
    outputs = {
        "repeat": "{d2, d2}",
        "tap": "{a0[32], d2, a0[0]}",
        "aliases": "{d1, d2}",
        "forks": "{d2, d2}",
    }
    last = 66 * len(list(groups(n))) - 1
    hi = 2 if layout == "tap" else 1
    declarations, loads, muxes, terms = [], [], [], []
    for i, width in groups(n):
        declarations.append(f"    logic [{width + 1}:0] a{i};")
        loads.append(f"        a{i} <= x[{66 * i} +: {width + 2}];")
        wires = []
        for j, bit in enumerate(columns(width)):
            wire = f"s{i}_{j}"
            muxes.append(f"    wire {wire} = a{i}[{bit}] ? l : r;")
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
                if layout == "forks"
                else ["    wire d1 = d;"]
            ),
            "    wire d2 = d1;",
            f"    always_ff @(posedge dst_clk) q <= {outputs[layout]};",
            "endmodule",
            "",
        ]
    )


def labels(n, layout):
    """Each source bit, capture bit and role follows from the mux wiring."""
    for dst in [1] if layout == "tap" else [0, 1]:
        for i, width in groups(n):
            for bit in columns(width):
                yield f"a{i}", bit, dst, "control"
        for data in ("l", "r"):
            yield data, 0, dst, "data"
    if layout == "tap":
        yield "a0", 0, 0, "data"
        yield "a0", 32, 2, "data"


def check(n, layout):
    wires, ffs, cells = read_pins(design(n, layout))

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
    if layout == "forks":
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
    else:
        assert capture == wires["d2"] * 2
    assert sorted(parity[wires["d"][0]]) == sorted(
        wires[f"t{i}"][0] for i, _ in groups(n)
    )
    for i, width in groups(n):
        assert d(f"a{i}") == wires["x"][66 * i : 66 * i + width + 2]
        term = wires[f"t{i}"]
        leaves = [wires[f"s{i}_{j}"][0] for j in range(width)]
        assert sorted(parity.get(term[0], term)) == sorted(leaves)
        for bit, wire in zip(columns(width), leaves, strict=True):
            gate = mux[wire]
            assert gate["A"] == wires["r"] and gate["B"] == wires["l"]
            assert gate["S"] == [wires[f"a{i}"][bit]]
    return sum(1 for _ in labels(n, layout))


if __name__ == "__main__":
    for n in (5000, 8193, 17500):
        print("forks", n, check(n, "forks"), "pin roles", flush=True)
    for layout in ("repeat", "tap", "aliases"):
        for n in (4094, 4095, 5000, 8193, 17500, 19456, 24577, 32768):
            print(layout, n, check(n, layout), "pin roles", flush=True)
