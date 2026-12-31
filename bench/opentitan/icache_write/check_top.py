"""Verify the write labels on the actual flattened Earlgrey SRAM ports."""

import argparse
import json
import subprocess
import sys
from functools import cache
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.hold_flash.flash import TOP, cone, index, module
from bench.opentitan.icache_write.labels import (
    BANKS,
    CACHE,
    DEPTH,
    LINE,
    encoder,
    export,
)

HERE = Path(__file__).resolve().parent


def extract(top):
    """Bind each beat to its static write port and all async reads of the same row."""
    drivers = index(top)
    wires = top["netnames"]
    ram = CACHE + "fill_data_q"

    def root(bit):
        seen = set()
        while (d := drivers.get(bit)) and d[1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Loop in memory wiring")
            seen.add(bit)
            bit = d[1]["connections"]["A"][d[2]]
        return bit

    def bits(name):
        return wires[name]["bits"]

    def check_memory(name, width, depth):
        m = top["memories"][name]
        if (m["width"], m["size"], m["start_offset"]) != (width, depth, 0):
            raise ValueError(f"Unexpected geometry for {name}")

    check_memory(ram, 64, 4)
    banks = {bank + "mem": i for i, bank in enumerate(BANKS)}
    for key in banks:
        check_memory(key, LINE, DEPTH)
    inputs = {"arb": bits(CACHE + "fill_ram_arb"),
              "load": list(map(root, bits(CACHE + "fill_data_en")))}
    outputs, reads = {}, {}
    for cell in top["cells"].values():
        kind = cell["type"]
        if kind not in ("$memwr_v2", "$memrd_v2"):
            continue
        params = cell["parameters"]
        name = params["MEMID"].lstrip("\\")
        if name != ram and name not in banks:
            continue
        pins = cell["connections"]
        row = -1
        if name == ram:
            row = int("".join(map(root, reversed(pins["ADDR"]))), 2)
            if row not in range(4) or len(pins["DATA"]) != 64:
                raise ValueError("Unexpected fill-buffer address or width")
        if kind == "$memrd_v2":
            if name == ram:
                if int(params["CLK_ENABLE"], 2) or list(map(root, pins["EN"])) != ["1"]:
                    raise ValueError("Expected an unconditional asynchronous read")
                key = f"read{len(reads)}"
                inputs[key], reads[key] = pins["DATA"], row
            continue
        scope = CACHE if name == ram else BANKS[banks[name]]
        if (not int(params["CLK_ENABLE"], 2) or not int(params["CLK_POLARITY"], 2)
                or list(map(root, pins["CLK"])) != list(map(root, bits(scope + "clk_i")))):
            raise ValueError(f"Unexpected write clock on {name}")
        if name == ram:
            # Inactive D lanes are X in the Slang write port. Prove the
            # matching enable masks independently below.
            active = [i for i, b in enumerate(pins["DATA"]) if root(b) != "x"]
            if active not in (list(range(32)), list(range(32, 64))):
                raise ValueError("Unexpected fill-data beat")
            key = f"enable{2 * row + active[0] // 32}"
            if key in outputs or len(pins["EN"]) != 64:
                raise ValueError("Ambiguous fill-data writer")
            outputs[key] = pins["EN"]
        else:
            i = banks[name]
            if (f"data{i}" in outputs or pins["DATA"] != bits(scope + "wdata_i")
                    or len(pins["DATA"]) != LINE or len(pins["EN"]) != LINE
                    or pins["ADDR"] != bits(scope + "addr_i") or len(pins["ADDR"]) != 8
                    or list(map(root, bits(scope + "wmask_i"))) != ["1"] * LINE):
                raise ValueError(f"Unexpected write port on {name}")
            inputs[f"req{i}"] = bits(scope + "req_i")
            inputs[f"wr{i}"] = bits(scope + "write_i")
            outputs[f"data{i}"] = pins["DATA"]
            outputs[f"en{i}"] = pins["EN"]
    if len(outputs) != 12 or set(reads.values()) != set(range(4)):
        raise ValueError("Missing fill-data writer, reader or bank")
    roots = [b for values in outputs.values() for b in values]
    leaves = [b for values in inputs.values() for b in values]
    if len(set(leaves)) != len(leaves) or len(inputs["arb"]) != 4 or len(inputs["load"]) != 8:
        raise ValueError("Unexpected alias or input width at the cut")
    cells, extra = cone(drivers, set(leaves), roots, None)
    if extra:
        raise ValueError("Additional register in the combinational cut")
    return module(cells, inputs, outputs), reads


def support(cut, reads):
    """Walk individual DATA lanes. A mux select must end at the arbiter cut."""
    pins = {name: item["bits"] for name, item in cut["ports"].items()}
    leaves = {pin: (row, i) for name, row in reads.items() for i, pin in enumerate(pins[name])}
    drivers = index(cut)

    @cache
    def visit(bit):
        if bit in ("0", "1"):
            return set()
        if bit in leaves:
            return {leaves[bit]}
        _, cell, i = drivers[bit]
        kind, p = cell["type"], cell["connections"]
        if kind == "$buf":
            return visit(p["A"][i])
        if kind == "$reduce_xor":
            return set().union(*(visit(b) for b in p["A"]))
        if kind == "$or" or (kind == "$mux" and p["S"][0] in pins["arb"]):
            return visit(p["A"][i]) | visit(p["B"][i])
        raise ValueError(f"Unexpected {kind} or mux select on the write data path")

    return {(row, i, w, j) for w in range(2) for j, b in enumerate(pins[f"data{w}"])
            for row, i in visit(b)}


def prove(tmp, cut, reads, masks, yosys):
    """Compare both banks and all write enables for arbitrary binary inputs."""
    (tmp / "cut.json").write_text(json.dumps({"modules": {"gate": cut}}))
    decl, bindings, checks = [], [], []
    for name, row in reads.items():
        bindings.append(f".{name}(payload[{64 * row} +: 64])")
    for name, p in cut["ports"].items():
        if p["direction"] == "output":
            decl.append(f"wire [{len(p['bits'])-1}:0] {name};")
        if name not in reads:
            bindings.append(f".{name}({name})")
    lines = ["module check(input [255:0] payload, input [3:0] arb, input [7:0] load,",
             "             input req0, req1, wr0, wr1, output ok);",
             *decl, "gate dut(" + ", ".join(bindings) + ");",
             "wire [63:0] chosen = " + " | ".join(
                 f"({{64{{arb[{i}]}}}} & payload[{64*i} +: 64])" for i in range(4)) + ";",
             "wire [77:0] expected;"]
    for j in range(LINE):
        beat, lane = divmod(j, 39)
        taps = [f"chosen[{32*beat+i}]" for i, m in enumerate(masks) if (m >> lane) & 1]
        lines.append(f"assign expected[{j}] = " + " ^ ".join(taps) + ";")
    for w in range(2):
        checks.extend((f"data{w} == expected", f"en{w} == {{78{{req{w} & wr{w}}}}}"))
    for i in range(8):
        mask = 0xffffffff << (32 * (i % 2))
        checks.append(f"enable{i} == (load[{i}] ? 64'h{mask:x} : 64'b0)")
    lines.extend(["assign ok = " + " && ".join(f"({c})" for c in checks) + ";", "endmodule"])
    (tmp / "check.sv").write_text("\n".join(lines) + "\n")
    script = ("read_json cut.json; read_verilog -sv check.sv; hierarchy -check -top check; "
              "flatten; proc; opt; techmap; opt; abc -g AND; opt; check -assert; sat -verify -prove ok 1")
    subprocess.run([yosys, "-qp", script], cwd=tmp, check=True, timeout=60)


def verify(args):
    masks = encoder()
    rtl = args.checkout.resolve() / "hw/ip/prim/rtl/prim_secded_39_32_enc.sv"
    with TemporaryDirectory() as folder:
        tmp = Path(folder)
        subprocess.run([args.iverilog, "-g2012", "-s", "impulse", "-o", "sim", rtl, HERE / "impulse.sv"],
                       cwd=tmp, check=True, timeout=30)
        raw = subprocess.check_output([args.vvp, "sim"], cwd=tmp, text=True, timeout=30)
        if [int(line, 16) for line in raw.splitlines()] != [0, *masks]:
            raise ValueError("Encoder impulse response differs from encoder.csv")
        with args.net.open() as stream:
            cut, reads = extract(json.load(stream)["modules"][TOP])
        expected = {(r, 32*h+i, w, 39*h+j)
                    for r in range(4) for h in range(2) for i, m in enumerate(masks)
                    for w in range(2) for j in range(39) if (m >> j) & 1}
        observed = support(cut, reads)
        if expected != observed:
            raise ValueError(f"Unexpected gate support, first difference {min(expected ^ observed)}")
        prove(tmp, cut, reads, masks, args.yosys)
    if args.csv:
        export(args.csv)
    total = 4 * 64 * len(BANKS) * LINE
    print(json.dumps({"positive": len(expected), "negative": total - len(expected), "sat": "proved"}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", required=True, type=Path, help="Flattened Earlgrey Yosys-Slang JSON")
    parser.add_argument("--checkout", required=True, type=Path, help="OpenTitan checkout for encoder RTL")
    parser.add_argument("--csv", type=Path, help="Export all write-port labels after verification")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--iverilog", default="iverilog")
    parser.add_argument("--vvp", default="vvp")
    verify(parser.parse_args())
