"""Check the fixed labels against Yosys pins and all 128 current FF states."""

import csv
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from check_wide import read_pins

SOURCES = ("sel_q", "alt_q", "a_q", "b_q", "c_q", "d_q")
STATES = range(1 << (len(SOURCES) + 1))


def cases():
    template = (HERE / "mux.sv").read_text()
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if [row["case"] for row in rows] != list(map(str, range(8))) or template.count("CASE = 0") != 1:
        raise ValueError("Expected eight indexed cases and one CASE parameter")
    for row in rows:
        rtl = template.replace("CASE = 0", "CASE = " + row["case"])
        yield row["name"], rtl, {name: row[name] for name in SOURCES}


def classify(rtl):
    wires, flops, cells = read_pins(rtl)
    mux = {}
    for cell in cells.values():
        ports = cell["connections"]
        if cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2):
            continue
        if cell["type"] != "$mux":
            raise ValueError(f"Unexpected logic in mux example: {cell['type']}")
        (select,) = ports["S"]
        for y, a, b in zip(ports["Y"], ports["A"], ports["B"], strict=True):
            mux[y] = select, a, b

    signals = {}
    roles = {name: set() for name in SOURCES}
    for i, name in enumerate((*SOURCES, "first_q")):
        (q,) = wires[name]
        flop = flops[(q,)]
        if name == "first_q":
            if flop["CLK"] != wires["dst_clk"]:
                raise ValueError("Wrong capture clock")
        elif flop["CLK"] != wires["src_clk"] or flop["D"] != wires[name[:-1] + "i"]:
            raise ValueError(f"Wrong launch FF for {name}")
        signals[q] = name, [(state >> i) & 1 for state in STATES]

    (capture,) = flops[tuple(wires["first_q"])]["D"]

    def table(bit, role):
        if bit in ("0", "1"):
            return [int(bit)] * len(STATES)
        if bit in signals:
            name, column = signals[bit]
            if name != "first_q":
                roles[name].add(role)
            return column
        # A mux inside an enable still feeds control through both data arms.
        select, a, b = mux[bit]
        s, low, high = table(select, "control"), table(a, role), table(b, role)
        return [high[i] if s[i] else low[i] for i in STATES]

    d = table(capture, "data")
    actual = {}
    for i, name in enumerate(SOURCES):
        changes = any(d[state] != d[state ^ (1 << i)] for state in STATES)
        if changes != bool(roles[name]) or len(roles[name]) > 1:
            raise ValueError(f"Ambiguous role or insensitive source: {name}")
        actual[name] = next(iter(roles[name]), "absent")
    return actual


if __name__ == "__main__":
    counts = Counter()
    for case, rtl, expected in cases():
        actual = classify(rtl)
        if actual != expected:
            raise ValueError(f"{case}: expected {expected}, got {actual}")
        counts.update(actual.values())
    print(
        f"Verified {sum(counts.values())} directed FF pairs across {len(STATES)} states per case: {dict(counts)}"
    )
