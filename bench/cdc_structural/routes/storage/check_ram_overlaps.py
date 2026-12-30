"""Direct masked RAM read/write intersections from independent address pins."""

from itertools import product

if __package__:
    from .check_ram_reads import netlist, pins, wires
else:
    from check_ram_reads import netlist, pins, wires


LIMIT_MASK = "xxx0xx0xx0xx0xx0"
OVERLAP_LIMIT = ("xxxxx0xx0xxxxxx0", "xxxxx0xxxxxx0xx0")
EVEN = "xxxxxxxxxxxxxxx0"


def cases():
    masks = (
        "xxxxxxxxxx0",
        "xxxxxxxxxx1",
        "xxxxxxxxx00",
        "xxxxxxxxx01",
        "xxxxxxxxx10",
        "xxxxxxxxx11",
        "xxxxx0xxxxx",
        "1xxxxxxxxxx",
    )
    pair = ("xxxxxxxx000", "xxxxxxxx100")
    writes = [(mask,) for mask in masks] + [pair, pair[::-1]]
    yield from product(writes, masks, (False, True))


def overlaps():
    # Check subtraction, containment and equality after restricting to
    # the selected rows. The last two patterns use multiple read groups
    # and no reachable writes, respectively.
    high = "1xxxxxxxxxx"
    pair = ("xxxxxxxxxx0", "xxxxxxxxx0x")
    for writes, read in (
        (pair, high),
        (("xxxxxxxxx00", "xxxxxxxxxx0"), high),
        (("1xxxxxxxxx0", "xxxxxxxxxx0"), high),
        (("xxxxxxxx1x0", "xxxxxx0xx0x"), high),
        ((*pair, "xxxxxxxx0xx"), high),
        ((*pair, "xxxxxxxxxx1"), high),
        (pair, "xxxx0xxxxxx"),
        (("0xxxxxxxxx0", "0xxxxxxxx0x"), high),
    ):
        yield from product((writes, writes[::-1]), (read,), (False, True))


PRESSURE_WRITES = (
    "xxx0x0xxx0xxxx",
    "x01xxxx0xx01xx",
    "xxxx1xxxxxxx0x",
    "xx0xxxx11xx0xx",
)
PRESSURE_READ = "xxxx0xxxxxxxxx"


def uneven():
    # Most groups fit one equal share. Other groups can use the slack.
    # The last mask needs more than 256 lanes over the whole read.
    yield (
        ("1xxxxxx0xxxx0x", "1x10xxxxxx1x1x", "xxxxxxxxxx11xx", "xx1x0xxxxxx1xx"),
        "xxx1xxxxx0xxxx",
        True,
    )
    yield (
        ("x0xxxxxx0xxx10", "xxx1xx0x0x0x0x", "xxxxx1xxxx0xxx", "xxxxx1xx0xxx00"),
        "xx1x1xxxx0xxxx",
        True,
    )
    yield PRESSURE_WRITES, PRESSURE_READ, True
    yield ("xxxxx1xxxxxx1x", "xxx1xxxx1xx0xx", "x0xxx1xxx001xx"), "xxxx1xxxxxxxxx", True
    yield ("xxx1xxxxx0xxxx", "xx1x1x111xxxxx", "xx0x0x10xxxxxx"), "xxxxxxx01xxxxx", True
    yield (
        ("xxxxxx0xxxxxx", "xxxxxxxx1xxxx", "xxxxx111xxxxx", "xxx0xxxx0xxxx"),
        "xxxx0xxxx1xxx",
        False,
    )


def boundaries():
    # Disjoint writes, overlapping writes, and 256 vs 512 repeat groups.
    yield ("xxxxxxxx000", "xxxxxxxx011", "xxxxxxxx101"), "1xxxxxxxxxx", True
    yield ("xxxxxxxxxx0", "xxxxxxxxx0x"), "1xxxxxxxxxx", True
    yield (LIMIT_MASK,), EVEN, True
    yield ("xxx0xxx0xxx0xxx0",), EVEN, False
    # The two writes need 1 and 256 groups. Roll back either prefix.
    pair = ("0xxxxxxxxxxxxxx0", "1xxx0xxx0xxx0xx0")
    yield pair, EVEN, False
    yield pair[::-1], EVEN, False
    # A disjoint cover of these overlapping writes needs 128 + 128
    # or 128 + 256 groups with the same mask order in both directions.
    for writes in (OVERLAP_LIMIT, OVERLAP_LIMIT[::-1]):
        yield writes, EVEN, True
    pair = ("xxxxxx0xxx0xxxx0", "xxx0xx0xxxxxxxx0")
    for writes in (pair, pair[::-1]):
        yield writes, EVEN, False
    # 128 original read groups leave room for two masks in each.
    # Subtracting the common rows would require three masks.
    pair = ("xxxxxxxxxxxxxx00", "xxxxxxxxxxxx00xx")
    for writes in (pair, pair[::-1]):
        yield writes, "xxxxxxx0xxxxxxxx", False


def design(writes, read, descending, via=False, copies=1):
    def address(bus, mask):
        assert len(mask) == len(read)
        terms = [
            f"{bus}[{j}]" if bit == "x" else f"1'b{bit}"
            for j, bit in enumerate(mask[::-1])
        ]
        return "{" + ", ".join(reversed(terms)) + "}"

    last = (1 << len(read)) - 1
    shape = f"{last}:0" if descending else f"0:{last}"
    body = " ".join(
        f"mem[{address('wa', mask)}] <= d[{i}];" for i, mask in enumerate(writes)
    )
    data = f"mem[{address('idx', read)}][3]"
    width = f"[{copies - 1}:0] " if copies > 1 else ""
    taps = [f"selected_{i}" for i in range(copies)]
    tap = " ".join(f"wire {name} = {data};" for name in taps) if via else ""
    terms = taps[::-1] if via else [data] * copies
    captured = terms[0] if copies == 1 else "{" + ", ".join(terms) + "}"
    return f"""module top(input logic a,b, input logic [{len(read) - 1}:0] wa,idx,
           input logic [{len(writes) - 1}:0][3:0] d, output logic {width}q);
    logic [3:0] mem [{shape}];
    always @(posedge a) begin {body} end
    {tap}
    always @(posedge b) q <= {captured};
endmodule
"""


def rows(mask):
    fixed = int("".join("0" if v == "x" else "1" for v in mask), 2)
    value = int(mask.replace("x", "0"), 2)
    return {i for i in range(1 << len(mask)) if i & fixed == value}


def labels(writes, read, descending):
    possible = rows(read) & set().union(*(rows(w) for w in writes))
    last = (1 << len(read)) - 1
    return {(4 * (i if descending else last - i) + 3, 0, "data") for i in possible}


def check(writes, read, descending, via=False, copies=1):
    m = netlist(design(writes, read, descending, via, copies))
    n = wires(m)
    rd = pins(m, "$memrd_v2")
    (ff,) = pins(m, "$dff")
    wr = pins(m, "$memwr_v2")
    assert ff["CLK"] == n["b"] and ff["Q"] == n["q"]
    assert len(ff["D"]) == copies and set(ff["D"]) == {r["DATA"][3] for r in rd}
    assert len(wr) == len(writes)
    assert len(set(n["wa"] + n["idx"])) == 2 * len(read)
    assert m["memories"]["mem"]["size"] == 1 << len(read)

    def connected(port, bus, mask):
        for i, (pin, v) in enumerate(zip(port["ADDR"], reversed(mask), strict=True)):
            assert pin == (n[bus][i] if v == "x" else v)

    for port in rd:
        connected(port, "idx", read)
    for i, mask in enumerate(writes):
        (w,) = [p for p in wr if p["DATA"] == n["d"][4 * i : 4 * i + 4]]
        assert w["CLK"] == n["a"] and w["EN"] == ["1"] * 4
        connected(w, "wa", mask)
    return copies * len(labels(writes, read, descending))


if __name__ == "__main__":
    counts = [check(*case) for case in cases()]
    print(
        len(counts),
        "designs,",
        sum(bool(n) for n in counts),
        "live FF pairs,",
        sum(counts),
        "Q pins",
    )
    overlap_counts = [check(*case) for case in overlaps()]
    print(
        len(overlap_counts),
        "overlap designs,",
        sum(bool(n) for n in overlap_counts),
        "live FF pairs,",
        sum(overlap_counts),
        "Q pins",
    )
    for writes, read, exact in uneven():
        for descending, via in product((False, True), repeat=2):
            count = check(writes, read, descending, via)
            print(
                read, descending, via, "fits" if exact else "overflows", count, "Q pins"
            )
    for copies, via in product((16, 17), (False, True)):
        count = check(PRESSURE_WRITES, PRESSURE_READ, True, via, copies)
        print(copies, "uneven reads", via, count, "pin pairs")
    for writes, read, exact in boundaries():
        print(
            writes,
            read,
            "exact" if exact else "conservative",
            check(writes, read, True, via=True),
            "Q pins",
        )
    for writes, copies, via in product(
        ((LIMIT_MASK,), OVERLAP_LIMIT), (15, 16), (False, True)
    ):
        count = check(writes, EVEN, True, via=via, copies=copies)
        print(
            len(writes),
            "writers",
            copies,
            "reads",
            "via wires" if via else "direct",
            count,
            "pin pairs",
        )
