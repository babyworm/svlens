"""Score a single crossing from its actual readers under both mux settings."""

import csv
from pathlib import Path

from check_wide import read_pins

HERE = Path(__file__).resolve().parent


def readers():
    text = (HERE / "readers.sv").read_text()
    with (HERE / "readers.csv").open() as file:
        cases = list(csv.DictReader(file))
    for case in cases:
        lane, lo = int(case["launch_lane"]), int(case["repeated_lane"])
        for pad in ("x", "1'b0"):
            first = "{" + ",".join("s" if i == lane else pad for i in reversed(range(4))) + "}"
            for form in ("rep", "list"):
                bit = f"f[{lo}]"
                rep = f"{{{4-lo}{{{bit}}}}}" if form == "rep" else "{" + ",".join([bit] * (4 - lo)) + "}"
                word = f"{{{rep},f[{lo-1}:0]}}" if lo else rep
                writes = {"branches": f"if (en) q <= f; else q <= {word};",
                          "override": f"q <= f; if (!en) q <= {word};",
                          "part": f"q <= f; if (!en) q[3:{lo}] <= {rep};",
                          "mux": f"q <= en ? f : {word};",
                          "alias": "q <= selected;"}
                for kind, write in writes.items():
                    rtl = text.replace("{x,x,x,s}", first).replace("{4{f[0]}}", word).replace("q <= selected;", write)
                    yield f"{kind}_{lane}_{lo}_{pad}_{form}", rtl, case["role"]


def classify(rtl):
    wires, flops, cells = read_pins(rtl)
    pins = {}
    for name in ("s", "f", "q"):
        ff = flops[tuple(wires[name])]
        assert ff["CLK"] == wires["a" if name == "s" else "b"]
        pins[name] = ff["D"]
    assert pins["s"] == wires["d"]
    launch, = wires["s"]
    target, = [wire for wire, data in zip(wires["f"], pins["f"], strict=True) if data == launch]
    gates = {}
    for cell in cells.values():
        if cell["type"] == "$dff":
            continue
        gate = cell["connections"]
        if cell["type"] == "$logic_not":
            assert gate["A"] == wires["en"]
            continue
        assert cell["type"] == "$mux" and gate["S"] == wires["en"], cell
        for y, a, b in zip(gate["Y"], gate["A"], gate["B"], strict=True):
            gates[y] = {a, b}
    reads = [gates.get(wire, {wire}) for wire in pins["q"]]
    assert all(pair <= set(wires["f"]) for pair in reads)
    active = [pair for pair in reads if target in pair]
    assert active
    if {target} not in active:
        return "mixed"
    return "tap" if len(active) > 1 else "copy"


def check_fanout():
    wires, flops, _ = read_pins((HERE / "fanout.sv").read_text())
    s, = wires["s"]
    t, = wires["t"]
    first = wires["f"]
    assert flops[tuple(first)]["D"] == [s, s, t, s, s]
    readers = flops[tuple(wires["q"])]["D"]
    assert [readers.count(bit) for bit in first] == [1, 1, 2, 1, 1]


if __name__ == "__main__":
    check_fanout()
    total = 0
    for label, text, expected in readers():
        found = classify(text)
        assert found == expected, (label, found, expected)
        total += 1
    print(f"Verified {total} packed first-stage readers.")
