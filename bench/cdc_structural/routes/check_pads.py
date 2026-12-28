"""Trace every selectable Q through the synthesized output muxes."""

import csv
from pathlib import Path

from check_wide import read_pins

HERE = Path(__file__).resolve().parent


def span(field):
    if not field:
        return range(0)
    low, high = map(int, field.split(".."))
    return range(low, high + 1)


def pads():
    with (HERE / "pads.csv").open() as stream:
        for row in csv.DictReader(stream):
            expected = {k: clk for clk in "ab" for k in span(row["clock_" + clk])}
            for i in range(int(row["first"]), int(row["last"]) + 1):
                yield row["port"], i, expected


def verify():
    wires, flops, cells = read_pins((HERE / "pads.sv").read_text())
    gates = {c["connections"]["Y"][0]: (c["type"], c["connections"])
             for c in cells.values() if c["type"] != "$dff"}
    count = 0
    for name, i, expected in pads():
        kind, mux = gates[wires[name][i]]
        assert kind == "$mux" and mux["S"] == [wires["sleep"][i]]
        assert mux["B"] == [wires["held"][i]]
        assert flops[tuple(wires["held"])]["CLK"] == wires["clk_a"]
        kind, table = gates[mux["A"][0]]
        assert kind == "$shiftx" and table["B"] == wires["sel"][i * 7:i * 7 + 7]
        assert table["A"][:3] == ["0", "1", "0"] and table["A"][99:] == ["0"] * 29
        for k, q in enumerate(table["A"][3:99]):
            reg = flops[(q,)]
            assert reg["D"] == [wires["i"][k]]
            assert reg["CLK"] == wires["clk_" + expected[k]], (name, i, k)
            count += 1
    print(f"Verified {count} selectable FF connections and their clock pins.")


if __name__ == "__main__":
    verify()
