"""Verify each SPI filter source against both receiver lanes."""

import argparse
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate
from bench.opentitan.hold_flash.flash import index, yosys
from bench.opentitan.spi_filter.check_top import extract, prove

STEM = "u_spi_device."
DEST = "u_passthrough.cmd_filter"
SOURCES = {"cfg_q": 256}
SINKS = {"cmd_filter": 2}


def top_labels():
    """Enumerate all 512 pin pairs before looking at any analysis results."""
    sources, paths = {}, {}
    for i in range(256):
        src = f"u_reg.u_cmd_filter_{i // 32}_filter_{i}.q"
        sources[src] = 1
        paths[src, DEST] = {(0, i % 2, "data")}
    return sources, {DEST: 2}, paths


def cases():
    rtl = (HERE / "filter.sv").read_text()
    base = "{opcode_d[6:0], 1'b0}"
    if rtl.count(base) != 1:
        raise ValueError("Expected one aligned index")
    for name, expr, live, flipped in (
        ("aligned", base, range(256), False),
        ("odd", "{1'b0, opcode_d[5:0], 1'b1}", range(1, 129), True),
        ("spaced", "{opcode_d[5:0], 2'b10}", [i for i in range(256) if i % 4 >= 2], False),
    ):
        paths = {(i, (i % 2) ^ flipped, "data") for i in live}
        yield name, rtl.replace(base, expr), {("cfg_q", "cmd_filter"): paths}


BENCH = """
module tb;
    logic src_clk=0, dst_clk=0, rst_ni=1, cmd_7th;
    logic [255:0] cfg_i, lo, hi;
    logic [7:0] opcode_d;
    wire [255:0] cfg_q;
    wire [1:0] cmd_filter;
    top dut(.*);
    initial begin
        #1 rst_ni=0; #1;
        if (cmd_filter !== 0 || cfg_q !== 0) $fatal(1, "reset");
        rst_ni=1;
        for (int i=0; i<256; ++i) begin
            cfg_i = 256'b1 << i;
            #1 src_clk=1; #1 src_clk=0;
            if (cfg_q !== cfg_i) $fatal(1, "launch");
            cmd_7th=1;
            for (int op=0; op<256; ++op) begin
                opcode_d=op;
                #1 dst_clk=1; #1 dst_clk=0;
                lo[op]=cmd_filter[0];
                hi[op]=cmd_filter[1];
            end
            $display("%h %h", lo, hi);
        end
        cfg_i='1; #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        if (cmd_filter !== 3) $fatal(1, "enabled");
        cmd_7th=0;
        cfg_i='0; #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        if (cmd_filter !== 3) $fatal(1, "disabled");
    end
endmodule
"""


def check_values(tmp, model, name, labels):
    # Check opcode order as well as pin membership. Permuting the rows
    # would leave the set of reachable bits unchanged.
    expected = [[0, 0] for _ in range(256)]
    for op in range(256):
        base = {"aligned": 2 * (op % 128), "odd": 2 * (op % 64) + 1, "spaced": 4 * (op % 64) + 2}[name]
        for j in range(2):
            expected[base + j][j] |= 1 << op
    actual = set()
    for i, row in zip(range(256), simulate(tmp, model, BENCH), strict=True):
        masks = [int(x, 16) for x in row.split()]
        if masks != expected[i]:
            raise ValueError(f"{name} {model}: wrong opcode mask at cfg_q[{i}]")
        actual.update((i, j, "data") for j, mask in enumerate(masks) if mask)
    if actual != labels:
        raise ValueError(f"{name} {model}: inconsistent simulation labels")


def check_paths(net, sources, previous, targets, selectors, labels):
    """Trace the input bits of both mux trees, including constant selector bits."""
    drivers = index(net)
    launch = {b: i for i, b in enumerate(sources)}
    if len(launch) != 256 or len(set(targets)) != 2 or not selectors.union(previous).isdisjoint(launch):
        raise ValueError("Missing or aliased filter pins")
    actual = set()
    for j, target in enumerate(targets):
        todo, seen = [target], set()
        while todo:
            b = todo.pop()
            if b in seen or b in previous:
                continue
            seen.add(b)
            if b in launch:
                actual.add((launch[b], j, "data"))
                continue
            _, cell, k = drivers[b]
            kind, pins = cell["type"], cell["connections"]
            if kind in ("$mux", "$_MUX_") and set(pins["S"]) <= selectors:
                todo.extend([pins["A"][k], pins["B"][k]])
            elif kind == "$shiftx":
                # A signed right shift must have a fixed zero sign bit.
                if int(cell["parameters"]["B_SIGNED"], 2) and pins["B"][-1] != "0":
                    raise ValueError("Unexpected signed index")
                offsets = {k}
                for i, bit in enumerate(pins["B"]):
                    if bit in selectors:
                        offsets |= {n + (1 << i) for n in offsets}
                    elif bit == "1":
                        offsets = {n + (1 << i) for n in offsets}
                    elif bit != "0":
                        raise ValueError(f"Unexpected index bit {bit}")
                todo.extend(pins["A"][n] for n in offsets)
            else:
                raise ValueError(f"Unexpected filter operator or selector at {kind}")
    if actual != labels:
        raise ValueError(f"Missing {labels - actual}, extra {actual - labels}")


def check_pins(net, labels):
    drivers = index(net)
    ports = {k: p["bits"] for k, p in net["ports"].items()}

    def register(key, clk):
        targets = []
        for bit in ports[key]:
            _, cell, lane = drivers[bit]
            kind, pins = cell["type"], cell["connections"]
            mapped = "$_DFF_PN0_" if key == "cfg_q" else "$_DFFE_PN0P_"
            if kind not in ("$aldff", mapped) or pins["Q"][lane] != bit:
                raise ValueError(f"Unexpected register type {kind} at {key}")
            if pins.get("C", pins.get("CLK")) != ports[clk] or pins.get("R", pins.get("ALOAD")) != ports["rst_ni"]:
                raise ValueError(f"Unexpected clock or reset at {key}")
            if kind == "$_DFFE_PN0P_" and pins["E"] != ports["cmd_7th"]:
                raise ValueError(f"Unexpected enable at {key}")
            targets.append(pins["D"][lane])
        return targets

    if register("cfg_q", "src_clk") != ports["cfg_i"]:
        raise ValueError("Unexpected launch permutation")
    targets = register("cmd_filter", "dst_clk")
    selectors = set(ports["opcode_d"] + ports["cmd_7th"])
    check_paths(net, ports["cfg_q"], ports["cmd_filter"], targets, selectors, labels)


def verify():
    for name, rtl, paths in cases():
        labels = paths["cfg_q", "cmd_filter"]
        with tempfile.TemporaryDirectory(prefix="spi_filter_") as work:
            tmp = Path(work)
            (tmp / "top.sv").write_text(rtl)
            check_values(tmp, "top.sv", name, labels)
            yosys(
                tmp,
                "lower",
                """
read_slang --top top top.sv
proc
check -assert
write_json proc.json
write_verilog -noattr proc.sv
opt -full
techmap
opt -full
check -assert
write_json mapped.json
write_verilog -noattr mapped.sv
""",
            )
            for stage in ("proc", "mapped"):
                net = json.loads((tmp / f"{stage}.json").read_bytes())["modules"]["top"]
                check_pins(net, labels)
                check_values(tmp, f"{stage}.sv", name, labels)
        print(f"{name}: {len(labels)} connected and {512 - len(labels)} absent pairs, 65536 captures per model")


def verify_top(net, checkout):
    sources, sinks, paths = top_labels()
    cut = extract(net, checkout, STEM, (sources, sinks, paths))
    expected = {(i, j, role) for i, name in enumerate(sources) for _, j, role in paths[name, DEST]}
    with tempfile.TemporaryDirectory(prefix="spi_cut_") as work:
        for model in (cut, prove(Path(work), cut)):
            ports = {k: v["bits"] for k, v in model["ports"].items()}
            selectors = set(ports["prefix"] + ports["enable"])
            check_paths(model, ports["cfg_q"], ports["previous"], ports["result"], selectors, expected)
    print("Earlgrey: 256 connected, 256 absent, SAT equivalent to all 128 constant selections")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, help="also verify a flattened Earlgrey Yosys-Slang netlist")
    parser.add_argument("--checkout", type=Path, default=HERE.parent / ".ot-src")
    args = parser.parse_args()
    verify()
    if args.net:
        verify_top(args.net, args.checkout)
