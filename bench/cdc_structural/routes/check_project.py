"""Check every destination bit by following positive OR logic back to Yosys Q pins."""

import csv
from itertools import permutations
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


def roles():
    template = (HERE / "roles.sv").read_text()
    with (HERE / "roles.csv").open() as stream:
        for row in csv.DictReader(stream):
            for n in (31, 32, 64, 65):
                rtl = template.replace("Rows = 32", f"Rows = {n}")
                if row["data"] == "0":
                    rtl = rtl.replace(", tag_q,", ", 1'b0,")
                if row["select"] == "0":
                    rtl = rtl.replace("tag_q ? word_q[1] : word_q[0]", "1'b0")
                yield rtl, n, row["data"] == "1", row["select"] == "1"


def declaration_orders():
    lines = (HERE / "declarations.sv").read_text().splitlines(keepends=True)
    for order in permutations(lines[1:4]):
        yield "".join([lines[0], *order, *lines[4:]])


def sampled_pairs():
    # Saturate twice so the same tag can survive a real sample, lose a
    # middle lane, or first appear after the final sample.
    for mode in ("middle", "high", "low"):
        for n in (1, 2, 3):
            parts = ["fan", "fan"]
            offset = {"middle": 1, "high": 0, "low": 2}[mode]
            parts.insert(offset, "{" + str(n) + "{tag}}")
            text = ", ".join(parts)
            rtl = f"""module top(input logic src_clk, dst_clk, input logic [2:0] din,
           output logic [{8191+n}:0] first_q, second_q);
    logic tag;
    logic [1:0] word_q;
    always_ff @(posedge src_clk) begin
        tag <= din[2];
        word_q <= din[1:0];
    end
    wire [127:0] row = {{64{{word_q}}}};
    wire [4095:0] fan = {{32{{row}}}};
    wire [{8191+n}:0] combined = {{{text}}};
    wire [{8191+n}:0] alias_q = combined;
    always_ff @(posedge dst_clk) begin
        first_q <= combined;
        second_q <= alias_q;
    end
endmodule
"""
            lo = 4096 * (2 - offset)
            yield mode, n, rtl, lo, True
            if n > 1:
                copies = rtl.replace(parts[offset], ", ".join(["tag"] * n))
                yield mode, n, copies, lo, False


def verify_sampled_pairs():
    pins = 0
    for mode, n, rtl, lo, _ in sampled_pairs():
        wires, flops, _ = read_pins(rtl)
        tag = wires["tag"]
        data = wires["word_q"]
        for bits, din in ((tag, wires["din"][2:]), (data, wires["din"][:2])):
            assert flops[tuple(bits)]["CLK"] == wires["src_clk"]
            assert flops[tuple(bits)]["D"] == din
        expected = data * (lo // 2) + tag * n + data * ((8192 - lo) // 2)
        for q in ("first_q", "second_q"):
            ff = flops[tuple(wires[q])]
            assert ff["CLK"] == wires["dst_clk"] and ff["D"] == expected, (mode, n, q)
            pins += len(expected)
    print(f"Verified {pins} D pins with tags inside and outside a sampled cone.")


def verify_orders():
    for rtl in declaration_orders():
        wires, flops, _ = read_pins(rtl)
        x, y, z = (wires[name] for name in "xyz")
        for i, bits in enumerate((x, y, z)):
            ff = flops[tuple(bits)]
            assert ff["D"] == wires["din"][i:i+1] and ff["CLK"] == wires["src_clk"]
        spread = (y + y + x + x) * 1024
        dst = flops[tuple(wires["dst"])]
        assert dst["D"] == spread + z + spread and dst["CLK"] == wires["dst_clk"]
    print("Verified the same 8,193 D pins for all six declaration orders.")


def verify_roles():
    for rtl, n, data, select in roles():
        wires, flops, cells = read_pins(rtl)
        tag, = wires["tag_q"]
        word = wires["word_q"]
        assert flops[(tag,)]["CLK"] == wires["src_clk"]
        assert flops[tuple(word)]["CLK"] == wires["dst_clk"]
        receiver = flops[tuple(wires["first_q"])]
        assert receiver["CLK"] == wires["dst_clk"]
        field = ["0", tag if data else "0", "0", "0"]
        if select:
            mux, = [cell["connections"] for cell in cells.values() if cell["type"] == "$mux"]
            assert mux["S"] == [tag] and mux["A"] + mux["B"] == word
            field[2], = mux["Y"]
        spread = word * (64 * n)
        assert receiver["D"] == spread + field + spread
    print("Verified 16 data, select and masked lane configurations.")


def crowded_mask():
    rtl, _ = next(distinct())
    rtl = rtl.replace("    always_ff @(posedge dst_clk) begin",
                      "    wire [N:0] alias_d = combined;\n    always_ff @(posedge dst_clk) begin")
    blocked = "{{N{1'b0}}, tag_q & 1'b0}"
    for first in (True, False):
        a, b = ("alias_d", blocked) if first else (blocked, "alias_d")
        update = f"if (data_i[0]) first_q <= {a}; else first_q <= {b};"
        yield rtl.replace("first_q <= combined;", update), first


def verify_crowded_mask():
    for rtl, first in crowded_mask():
        wires, flops, cells = read_pins(rtl)
        data = flops[tuple(wires["first_q"])]["D"]
        mux, = [cell["connections"] for cell in cells.values() if cell["type"] == "$mux"]
        assert mux["Y"] == data and mux["S"] == wires["data_i"][:1]
        assert mux["B" if first else "A"] == wires["tag_q"] + wires["words"]
        assert mux["A" if first else "B"] == ["0"] * 4097
    print("Verified both blocked and live arms above 4,096 distinct sources.")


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
    verify_roles()
    verify_crowded_mask()
    verify_orders()
    verify_sampled_pairs()
