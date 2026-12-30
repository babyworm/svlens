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


def design(n, depth, repeats=1):
    addr = (depth - 1).bit_length()
    width = 2 * n
    guard = " && ".join(["mask[i]"] * repeats)
    return f"""module top(input logic clk, src, input logic [{addr - 1}:0] addr, input logic [{n - 1}:0] wm,
    input logic [{width - 1}:0] v, output logic [{width - 1}:0] q);
    logic [{addr - 1}:0] idx;
    logic [{width - 1}:0] d, mem [{depth}];
    logic [{n - 1}:0] mask;
    always_ff @(posedge src) begin d<=v;idx<=addr;mask<=wm;end
    always_ff @(posedge clk)
       for (int i = 0; i < {n}; i++)
           if ({guard}) mem[idx][2*i+:2] <= d[2*i+:2];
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


def check(n, depth, repeats):
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(design(n, depth, repeats))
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
            assert en == wires["mask"][lane // 2]
            covered.append(lane)
    assert sorted(covered) == list(range(2 * n))
    present = sum(1 for _ in pins(n, depth))
    total = sum(len(wires[k]) for k in ("d", "mask", "idx")) * 2 * n * depth
    return present, total - present


if __name__ == "__main__":
    for groups, rows, repeats in cases():
        print(groups, rows, repeats, *check(groups, rows, repeats), flush=True)
