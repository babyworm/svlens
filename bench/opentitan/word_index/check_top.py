"""Check actual register cones on a cached, flattened Yosys-Slang Earlgrey netlist."""

import argparse
import hashlib
import json
import subprocess
import sys
import tempfile
from functools import cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import TOP, cone, index, module
from bench.opentitan.word_index.check_words import inventory

MEM = "u_dm_top.dap.i_dmi_cdc.i_cdc_req.storage"


def extract(top):
    drivers = index(top)

    def bits(name):
        # Named generate blocks contain the writers of the arrays.
        name = name.replace(".gen_depth_gt1.", ".").replace(".g_storage_mux.", ".")
        return top["netnames"][name]["bits"]

    def root(b):
        while (driver := drivers.get(b)) and driver[1]["type"] == "$buf":
            _, cell, lane = driver
            b = cell["connections"]["A"][lane]
        return b

    def register(name, width):
        q = bits(name)
        if len(q) != width or len(set(q)) != width:
            raise ValueError(f"Unexpected register width for {name}")
        d = []
        for b in q:
            _, cell, lane = drivers[b]
            p = cell["connections"]
            if (
                cell["type"] != ("$dff" if name.endswith(".storage") else "$aldff")
                or p["Q"][lane] != b
                or not int(cell["parameters"]["CLK_POLARITY"], 2)
            ):
                raise ValueError(f"Expected positive-edge FF for {name}")
            d.append(p["D"][lane])
        return q, d

    # Preserve the complete logic from the read register D pins back to every FF Q.
    pins = {}
    reads = set()
    responses = []
    for key, src, dst, width, _ in inventory():
        if key == "response":
            responses.append((src, dst, width))
        else:
            pins[key], _ = register(src, width)
            reads.add(dst)
    (read,) = reads
    _, result = register(read, 64)
    cells, regs = cone(drivers, set(), result, None)
    defined = [b for word in pins.values() for b in word]
    if len(set(defined)) != len(defined):
        raise ValueError("Aliased launch registers")
    pins["other"] = sorted(regs - set(defined))
    read_cut = module(cells, pins, {"result": result})
    for name, word in (
        ("hartsel", pins["ctrl"][16:17]),
        ("wdata_hartsel", bits("u_dm_top.i_dm_mem.wdata_i")[:1]),
    ):
        if list(map(root, bits("u_dm_top.i_dm_mem." + name))) != list(map(root, word)):
            raise ValueError(f"Unexpected selector wiring at {name}")

    # The async FIFO is still an RTL memory. Include both real ports and map it locally.
    ((src, dst, width),) = responses
    memory = top["memories"][MEM]
    if (
        src.replace(".g_storage_mux.", ".") != MEM
        or width != 164
        or (memory["width"], memory["size"], memory["start_offset"]) != (41, 4, 0)
    ):
        raise ValueError("Expected four 41-bit request words")
    ports = {n: c for n, c in top["cells"].items() if c.get("parameters", {}).get("MEMID") == "\\" + MEM}
    (reader,) = [c for c in ports.values() if c["type"] == "$memrd_v2"]
    (writer,) = [c for c in ports.values() if c["type"] == "$memwr_v2"]
    if (
        len(ports) != 2
        or int(reader["parameters"]["CLK_ENABLE"], 2)
        or not int(writer["parameters"]["CLK_ENABLE"], 2)
        or not int(writer["parameters"]["CLK_POLARITY"], 2)
    ):
        raise ValueError("Expected asynchronous read and positive-edge write")
    _, result = register(dst, 64)
    rd = reader["connections"]
    cells, regs = cone(drivers, set(rd["DATA"]), result + rd["ADDR"], None)
    write_pins = {b for word in writer["connections"].values() for b in word if isinstance(b, int)}
    response_cut = module(cells | ports, {"other": sorted(regs | write_pins)}, {"result": result})
    response_cut["memories"] = {MEM: memory}
    return read_cut, response_cut


def trace(net, response):
    ports = {k: v["bits"] for k, v in net["ports"].items()}
    if response:
        words = [net["netnames"][f"{MEM}[{j}]"]["bits"] for j in range(4)]
        sources = {"response": [b for word in words for b in word]}
    else:
        sources = {k: v for k, v in ports.items() if k not in ("other", "result")}
    return trace_gates(index(net), sources, ports["result"], ports["other"], response)


def trace_gates(drivers, sources, targets, other, response=False):
    origins = {b: (name, i) for name, word in sources.items() for i, b in enumerate(word)}
    ignored = set(other) | {"0", "1", "x"}

    @cache
    def walk(b):
        if b in ignored:
            return set()
        if b in origins:
            if response and drivers[b][1]["type"] not in ("$_DFF_P_", "$_DFFE_PP_"):
                raise ValueError("Expected a mapped storage FF")
            return {origins[b]}
        _, cell, _ = drivers[b]
        pins = cell["connections"]
        if cell["type"] not in ("$_MUX_", "$_AND_", "$_OR_", "$_NOT_", "$_XOR_") or any(
            len(w) != 1 for w in pins.values()
        ):
            raise ValueError(f"Unexpected gate {cell['type']}")
        return set.union(
            *(walk(word[0]) for p, word in pins.items() if cell["port_directions"][p] == "input")
        )

    observed = {name: set() for name in sources}
    for j, b in enumerate(targets):
        for name, i in walk(b):
            observed[name].add((i, j))
    return observed


def verify(cut, response):
    with tempfile.TemporaryDirectory(prefix="word_index_") as folder:
        tmp = Path(folder)
        (tmp / "cut.json").write_text(json.dumps({"modules": {"cut": cut}}))
        cmds = """read_json cut.json
check -assert
memory_map
check -assert
write_json words.json
techmap
opt_expr
opt_clean
check -assert
write_json mapped.json
opt
check -assert
write_json opt.json
"""
        if not response:
            (tmp / "pair.sv").write_bytes((HERE / "pair.sv").read_bytes())
            width = len(cut["ports"]["other"]["bits"])
            cmds += f"""design -reset
read_json cut.json
read_verilog -sv -D OTHER={width} pair.sv
hierarchy -top compare
flatten
techmap
opt_expr
opt_merge
opt_clean
check -assert
sat -set flip 0 -verify -prove changed 0
sat -set flip 0 -set-def-inputs -set-def changed -verify -prove changed 0
sat -set flip 1 -set-def-inputs -set-def changed -falsify -prove changed 0
"""
        (tmp / "check.ys").write_text(cmds)
        subprocess.run(["yosys", "-q", "-s", "check.ys"], cwd=tmp, check=True, timeout=90)
        if response:
            # opt_clean can drop payload FFs whose Q cannot reach these response bits.
            mapped = json.loads((tmp / "words.json").read_bytes())["modules"]["cut"]
            drivers = index(mapped)
            for j in range(4):
                word = mapped["netnames"][f"{MEM}[{j}]"]["bits"]
                cell = drivers[word[0]][1]
                if cell["type"] != "$dff" or len(word) != 41 or word != cell["connections"]["Q"]:
                    raise ValueError("Expected every request memory bit before pruning")
        for stage in ("mapped", "opt"):
            net = json.loads((tmp / f"{stage}.json").read_bytes())["modules"]["cut"]
            found = trace(net, response)
            for key, _, _, _, live in inventory():
                if (key == "response") != response:
                    continue
                delta = found[key] ^ {(i, j) for i in live for j in range(64)}
                if delta:
                    raise ValueError(f"{stage} {key}: {len(delta)} differences, first {min(delta)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, required=True, help="Flattened Earlgrey JSON")
    parser.add_argument("--checkout", type=Path, required=True, help="Pinned OpenTitan source tree")
    args = parser.parse_args()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        if hashlib.sha256((args.checkout / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected upstream revision in {path}")
    with args.net.open() as stream:
        read, response = extract(json.load(stream)["modules"][TOP])
    verify(read, False)
    verify(response, True)
    print("Verified both mapping stages and payload noninterference at the receiver D pins")
