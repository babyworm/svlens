"""Verify mask groups independently of whether the analyzer can enumerate them."""

import json
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

SIZES = ((4, 256), (8, 256), (16, 256), (17, 256), (2, 257), (256, 2), (257, 2))


def cases():
    for n, depth in SIZES:
        yield n, depth, 1
    # Two dynamic target indices, one RHS index and 13 predicate indices
    # consume 4096 expression slots. One redundant guard crosses the limit.
    yield 256, 2, 13
    yield 256, 2, 14


# Number of mask groups, rows, bits per group, loop syntax and packed order.
DEEP = (
    (1, 65536, 64, True, False),
    (1, 2560, 12, True, False),
    (1, 4096, 16, False, True),
    (1, 513, 5, False, False),
    (4, 512, 8, True, False),
    (3, 4096, 7, True, True),
)


def design(n, depth, repeats=1, group=2, loop=True, ascending=False):
    addr = (depth - 1).bit_length()
    width = group * n
    packed = f"[0:{width - 1}]" if ascending else f"[{width - 1}:0]"
    guard = " && ".join(["mask[i]"] * repeats)
    write = f"""for (int i = 0; i < {n}; i++)
           if ({guard}) mem[idx][{group}*i+:{group}] <= d[{group}*i+:{group}];"""
    if not loop:
        assert n == repeats == 1
        write = "if (mask[0]) mem[idx] <= d;"
    return f"""module top(input logic clk, src, input logic [{addr - 1}:0] addr, input logic [{n - 1}:0] wm,
    input logic {packed} v, output logic {packed} q);
    logic [{addr - 1}:0] idx;
    logic {packed} d, mem [{depth}];
    logic [{n - 1}:0] mask;
    always_ff @(posedge src) begin d<=v;idx<=addr;mask<=wm;end
    always_ff @(posedge clk)
       {write}
    assign q = mem[addr];
endmodule
"""


def pins(n, depth):
    for bit in range(2 * n * depth):
        lane = bit % (2 * n)
        yield "d", lane, bit, "data"
        yield "mask", lane // 2, bit, "control"
        for k in range((depth - 1).bit_length()):
            yield "idx", k, bit, "control"


def check(n, depth, repeats, group=2, loop=True, ascending=False):
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(design(n, depth, repeats, group, loop, ascending))
        script = (
            "read_slang --top top top.sv; proc; opt; check -assert; write_json net.json"
        )
        subprocess.run(
            ["yosys", "-q", "-m", "slang", "-p", script],
            cwd=tmp,
            check=True,
            timeout=60,
        )
        module = json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]
    wires = {k: v["bits"] for k, v in module["netnames"].items()}
    cells = module["cells"].values()
    ports = [c["connections"] for c in cells if c["type"] == "$memwr_v2"]
    assert len(ports) == n and module["memories"]["mem"]["size"] == depth
    launches = [c["connections"] for c in cells if c["type"] == "$dff"]
    for q, data in (("d", "v"), ("idx", "addr"), ("mask", "wm")):
        assert any(
            p["Q"] == wires[q] and p["D"] == wires[data] and p["CLK"] == wires["src"]
            for p in launches
        )

    # A disabled write can have arbitrary DATA. Only compare active lanes.
    buffers = {}
    for cell in cells:
        p = cell["connections"]
        if cell["type"] == "$mux" and p["A"] == ["0"] and p["B"] == ["1"]:
            buffers[p["Y"][0]] = p["S"][0]
    covered = []
    for p in ports:
        assert p["CLK"] == wires["clk"] and p["ADDR"] == wires["idx"]
        for lane, en in enumerate(p["EN"]):
            if en == "0":
                continue
            visited = set()
            while en in buffers:
                assert en not in visited
                visited.add(en)
                en = buffers[en]
            assert p["DATA"][lane] == wires["d"][lane]
            column = lane // group
            assert en == wires["mask"][n - 1 - column if ascending else column]
            covered.append(lane)
    assert sorted(covered) == list(range(group * n))
    present = (2 + len(wires["idx"])) * group * n * depth
    total = sum(len(wires[k]) for k in ("d", "mask", "idx")) * group * n * depth
    return present, total - present


if __name__ == "__main__":
    for groups, rows, repeats in cases():
        print(groups, rows, repeats, *check(groups, rows, repeats), flush=True)
    for case in DEEP:
        n, depth, group, loop, ascending = case
        print("deep", *case, *check(n, depth, 1, group, loop, ascending), flush=True)
