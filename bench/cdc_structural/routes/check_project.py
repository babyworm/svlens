"""Check every destination bit by following positive OR logic back to Yosys Q pins."""

import csv
from pathlib import Path

from check_wide import read_pins

HERE = Path(__file__).resolve().parent


def expected():
    with (HERE / "project.csv").open() as stream:
        for row in csv.DictReader(stream):
            yield row["dest"], [set(word) for word in row["from_lsb"].split()] * int(row["repeat"])


def captures():
    base = (HERE / "tag.sv").read_text()
    with (HERE / "tag.csv").open() as stream:
        for row in csv.DictReader(stream):
            rtl = base.replace("first_q[8192]", f"first_q[{row['read']}]")
            if row["position"] == "high":
                rtl = rtl.replace("{spread, tag_q}", "{tag_q, spread}")
            yield rtl, row["second"], int(row["read"])


def verify_captures():
    for rtl, label, lane in captures():
        wires, flops, _ = read_pins(rtl)
        first = wires["first_q"]
        data = flops[tuple(first)]
        second = flops[tuple(wires["second_q"])]
        assert second["CLK"] == data["CLK"] == wires["dst_clk"]
        assert second["D"] == [first[lane]]
        assert data["D"][lane] in wires[label + "_q"]
        assert flops[tuple(wires["tag_q"])]["CLK"] == wires["src_clk"]
        assert flops[tuple(wires["word_q"])]["CLK"] == wires["dst_clk"]
        assert data["D"].count(wires["tag_q"][0]) == 1
    print("Verified tag and word selections at the second FF.")


def distinct():
    base = (HERE / "distinct.sv").read_text()
    for lane in ("N", "0"):
        yield base.replace("first_q[N]", f"first_q[{lane}]"), lane == "0"


def verify_distinct():
    for rtl, copies in distinct():
        wires, flops, _ = read_pins(rtl)
        first = wires["first_q"]
        data = flops[tuple(first)]
        second = flops[tuple(wires["second_q"])]
        assert second["CLK"] == data["CLK"] == wires["dst_clk"]
        assert len(set(data["D"])) == len(first) == 4097
        assert data["D"][0] == wires["tag_q"][0]
        assert flops[tuple(wires["tag_q"])]["CLK"] == wires["src_clk"]
        assert all(flops[(q,)]["CLK"] == wires["dst_clk"] for q in data["D"][1:])
        assert second["D"] == [first[0 if copies else -1]]
    print("Verified distinct-source selections above the bit-route budget.")


def verify():
    wires, flops, cells = read_pins((HERE / "project.sv").read_text())
    samples = {bit: {str(i)} for i, bit in enumerate(wires["word_q"])}
    samples[wires["tag_q"][0]] = {"t"}
    for launch in ("word_q", "tag_q"):
        assert flops[tuple(wires[launch])]["CLK"] == wires["src_clk"]
    operands = {}
    for cell in cells.values():
        pins = cell["connections"]
        if cell["type"] == "$dff":
            continue
        if cell["type"] == "$reduce_or":
            result, = pins["Y"]
            operands[result] = set(pins["A"])
        else:
            assert cell["type"] == "$or"
            for y, a, b in zip(pins["Y"], pins["A"], pins["B"], strict=True):
                operands[y] = {a, b}

    def sources(bit):
        if bit not in samples:
            samples[bit] = set().union(*(sources(i) for i in operands[bit]))
        return samples[bit]

    count = 0
    for dest, bits in expected():
        capture = flops[tuple(wires[dest])]
        assert capture["CLK"] == wires["dst_clk"]
        assert [sources(b) for b in capture["D"]] == bits, dest
        count += len(bits)
    print(f"Verified {count} D pins through Yosys OR gates and wires.")


if __name__ == "__main__":
    verify()
    verify_captures()
    verify_distinct()
