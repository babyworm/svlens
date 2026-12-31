"""Check the data and control pins of wide selectors against Yosys D/Q cones."""

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from check_wide import read_pins


def role_pins():
    pins = {}
    for dst in ("covered", "joined", "mixed", "updated", "last_wins", "hole", "rects"):
        width = 2 if dst in ("hole", "rects") else 1
        mixed = dst in ("mixed", "updated")
        roles = ("control", "data") if mixed else ("control",)
        pins["src", dst] = {(i, j, role) for i in range(3) for j in range(width) for role in roles}
        pins["tag", dst] = set() if dst == "last_wins" else {(0, 0, "data" if mixed else "control")}
    return pins


def cases():
    """Yield name, standalone RTL and (launch, capture) -> {(Q bit, D bit, role)}."""
    roles = (HERE / "roles.sv").read_text()
    for rows in (31, 32, 33):
        yield f"roles_{128*rows+1}", roles.replace("Rows = 32", f"Rows = {rows}"), role_pins()

    hard = (HERE / "hard.sv").read_text()
    for n in (4032, 4096):
        for where in ("low", "high"):
            rtl = hard.replace("N = 4096", f"N = {n}")
            if where == "high":
                rtl = rtl.replace("{words, tag_q}", "{tag_q, words}")
            pins = {(f"rows[{i//64}].cols[{i%64}].q", "out"): {(0, 0, "data")} for i in range(n)}
            pins["tag_q", "out"] = {(0, 0, "control"), (0, 0, "data")}
            yield f"hard_{where}_{n+1}", rtl, pins

    sparse = (HERE / "sparse.sv").read_text()
    for variant, middle, bits in (
        ("low", "(&src[1:0]), src[1]", (0, 1)),
        ("all", "(&src), src[1]", (0, 1, 2)),
        ("gap", "(&{src[2], src[0]}), src[2]", (0, 2)),
    ):
        rtl = sparse.replace("(&src[1:0]), src[1]", middle)
        yield f"sparse_{variant}_4097", rtl, {
            ("src", "q"): {(i, 0, "control") for i in bits},
            ("tag", "q"): {(0, 0, "control")},
        }


def check(name, rtl, pins):
    """Trace each D bit to its launch Q pins before logic optimization."""
    wires, flops, cells = read_pins(rtl)
    width = int(name.rsplit("_", 1)[1])
    assert len(wires["bus"]) == width < 2 ** len(wires["pick"])
    launches = {}

    def ff(signal, clock):
        cell = flops[tuple(wires[signal])]
        assert cell["CLK"] == wires[clock]
        return cell["D"]

    def launch(signal, data, clock="src_clk"):
        assert ff(signal, clock) == data
        for i, bit in enumerate(wires[signal]):
            launches[bit] = signal, i

    if name.startswith("hard_"):
        launch("tag_q", wires["tag_i"])
        for i, bit in enumerate(wires["words"]):
            signal = f"rows[{i//64}].cols[{i%64}].q"
            launch(signal, [wires["data_i"][i]], "dst_clk")
            assert wires[signal] == [bit]
        words, tag = wires["words"], wires["tag_q"]
        assert wires["bus"] == (tag + words if "_low_" in name else words + tag)
    else:
        launch("src", wires["din"])
        launch("tag", wires["tag_i"])

    drivers = {pin: (cell["type"], cell["connections"], i) for cell in cells.values()
               for i, pin in enumerate(cell["connections"].get("Y", []))}
    external = set(wires["pick"] + wires.get("update", []))

    def walk(bit, role):
        if bit in external or bit in ("0", "1"):
            return set()
        if bit in launches:
            src, i = launches[bit]
            return {(src, i, role)}
        kind, conn, j = drivers[bit]
        if kind == "$mux":
            # A select anywhere along a route makes that route a control.
            return walk(conn["S"][0], "control") | walk(conn["A"][j], role) | walk(conn["B"][j], role)
        if kind == "$shiftx":
            # Each in-range index selects one bit of the same bus.
            assert j == 0 and conn["B"] == wires["pick"] and conn["A"] == wires["bus"]
            inputs = set(conn["A"])
        elif kind in ("$reduce_and", "$reduce_or", "$logic_and", "$reduce_bool"):
            inputs = conn["A"] + conn.get("B", [])
        else:
            raise ValueError(f"{name} has an unexpected {kind} cell")
        return set().union(*(walk(v, role) for v in inputs))

    captures = {dst for _, dst in pins}
    assert len(flops) == len({src for src, _ in pins}) + len(captures)
    actual = {pair: set() for pair in pins}
    for dst in captures:
        for j, bit in enumerate(ff(dst, "dst_clk")):
            for src, i, role in walk(bit, "data"):
                actual[src, dst].add((i, j, role))
    for pair, expected in pins.items():
        assert actual[pair] == expected, (name, pair, actual[pair], expected)


if __name__ == "__main__":
    seen = set()
    total = 0
    for name, rtl, pins in cases():
        assert name not in seen
        seen.add(name)
        check(name, rtl, pins)
        total += sum(map(len, pins.values()))
    print(f"Verified {total} pin and role combinations across {len(seen)} selectors.")
