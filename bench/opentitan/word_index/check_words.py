"""Ground truth for the Earlgrey word selectors and byte-loop reductions."""

import csv
from pathlib import Path

HERE = Path(__file__).resolve().parent


def inventory():
    seen = set()
    with (HERE / "top.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            key, src, dst = row["key"], row["source"], row["dest"]
            width = int(row["width"])
            live = list(map(int, row["live_offsets"].split()))
            if key in seen or sorted(set(live)) != live or not set(live) <= set(range(width)):
                raise ValueError(f"Invalid offset list for {key}")
            seen.add(key)
            yield key, src, dst, width, set(live)


def top_pairs():
    """Yield full register names and active (source Q offset, destination D offset) pairs."""
    for _, src, dst, _, live in inventory():
        yield "top_earlgrey." + src, "top_earlgrey." + dst, {(i, j) for i in live for j in range(64)}


# name, byte-loop form, selected bit, live payload bit, live mask bit
ADAPTERS = (
    ("loop_alias", "alias", 0, 0, 0),
    ("loop_valid", "valid", 0, 0, 0),
    ("loop_literal", "literal", 0, 0, 0),
    ("unrolled_alias", "unrolled", 0, 0, 0),
    ("loop_last", "alias", 31, 31, 3),
    ("loop_reverse", "reverse", 13, 21, 1),
    ("loop_slot", "variable", 0, 0, 0),
    ("read_guard", "read", 0, 0, 0),
)


def adapter(form, bit):
    slot = "0" if form == "literal" else "slot"
    if form == "variable":
        assign = "logic slot;\n    always_ff @(posedge src) slot <= slot_i;"
    else:
        assign = "wire slot = 1'b0;"
    depth = 2 if form == "variable" else 1
    gate = "valid" if form == "valid" else "active"
    guard = "" if form == "valid" else "active && "
    if form == "read":
        guard += "!we && "
    lane = "3-i" if form == "reverse" else "i"
    if form == "unrolled":
        writes = "\n".join(
            f"        word[slot][{8 * i} +: 8] = (mask[{i}] && we) ? payload[{8 * i} +: 8] : '0;"
            for i in range(4)
        )
    else:
        writes = f"""        for (int i = 0; i < 4; i++)
            word[{slot}][8*i +: 8] = (mask[i] && we) ? payload[8*({lane}) +: 8] : '0;"""
    if form == "valid":
        body = "\n".join("    " + line for line in writes.splitlines())
        writes = f"        if (valid) begin\n{body}\n        end"
    return f"""module top(input logic src, dst, {gate}, we, slot_i,
           input logic [31:0] p, input logic [3:0] m,
           input logic [1:0] options, output logic q);
    logic [31:0] payload;
    logic [3:0] mask;
    logic [{depth - 1}:0][31:0] word;
    always_ff @(posedge src) begin
        payload <= p;
        mask <= m;
    end
    {assign}
    always_comb begin
        word = '0;
{writes}
    end
    wire [31:0] packed_word = word[0];
    wire pick = packed_word[{bit}];
    always_ff @(posedge dst) q <= {guard}options[pick];
endmodule
"""


def flags(width):
    return f"""module top(input logic src, dst, input logic [{width - 1}:0] idx,
           input logic [1:0] code, output logic [63:0] q);
    logic [{width - 1}:0] select_q;
    logic [1:0] value_q;
    logic [7:0][7:0] words;
    always_ff @(posedge src) begin
        select_q <= idx;
        value_q <= code;
    end
    always_comb begin
        words = '0;
        words[12'(select_q) & 12'(3'b111)] = {{6'b0, value_q}};
    end
    always_ff @(posedge dst) q <= words;
endmodule
"""


def lookup(width):
    return f"""module top(input logic src, dst, input logic [6:0] idx,
           input logic [{2**width - 1}:0][31:0] data, output logic [31:0] q);
    logic [6:0] addr_q;
    logic [{2**width - 1}:0][31:0] words;
    always_ff @(posedge src) begin
        addr_q <= idx;
        words <= data;
    end
    wire [3:0] position = 4'({{1'b0, addr_q}} - 8'h04);
    always_ff @(posedge dst) q <= words[{width}'(position)];
endmodule
"""


def cases(*, view="mapped"):
    """Yield name, standalone RTL and (Q offset, D offset, RTL role) triples by source."""
    if view not in ("mapped", "settled"):
        raise ValueError(f"Unknown view {view}")
    for name, form, bit, payload, mask in ADAPTERS:
        pins = {"payload": {(payload, 0, "control")}, "mask": {(mask, 0, "control")}}
        if form == "variable":
            pins["slot"] = {(0, 0, "control")}
        if view == "settled" and form == "read":
            pins = {"payload": set(), "mask": set()}
        yield name, adapter(form, bit), pins

    for width in (1, 3):
        slots = range(2**width)
        yield (
            f"flags_{width}",
            flags(width),
            {
                "select_q": {(i, 8 * j + k, "control") for i in range(width) for j in slots for k in (0, 1)},
                "value_q": {(i, 8 * j + i, "data") for i in (0, 1) for j in slots},
            },
        )
        yield (
            f"lookup_{width}",
            lookup(width),
            {
                "addr_q": {(i, j, "control") for i in range(width) for j in range(32)},
                "words": {(32 * k + j, j, "data") for j in range(32) for k in slots},
            },
        )
