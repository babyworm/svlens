"""Validate fixed DATA masks on flattened Earlgrey, then prove each RAM write interface."""

import argparse
import json
import subprocess
import sys
from collections import defaultdict
from functools import cache
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.hold_flash.flash import FF, TOP, cone, index, module
from bench.opentitan.masked_ram.labels import CFG, DMEM, STACK, export, inventory


def verify_address(addr, reference, depth):
    if (addr != reference or len(addr) != (depth - 1).bit_length()
            or len(set(addr)) != len(addr) or not all(type(b) is int for b in addr)):
        raise ValueError("Expected distinct address lanes in port order")


def data_inputs(kind, p, i):
    """Return payload fan-in only. All select pins in these two cuts are dynamic."""
    if kind in ("$mux", "$bwmux"):
        return p["A"][i], p["B"][i]
    if kind == "$bmux" and len(p["A"]) == len(p["Y"]) << len(p["S"]):
        return p["A"][i::len(p["Y"])]
    if kind == "$demux" and len(p["Y"]) == len(p["A"]) << len(p["S"]):
        return [p["A"][i % len(p["A"])]]
    if kind == "$reduce_xor":
        return p["A"]
    if kind == "$and":
        return p["A"][i], p["B"][i]
    raise ValueError(f"Unexpected gate or width on RAM DATA path: {kind}")


class Net:
    def __init__(self, top):
        self.top = top
        self.drivers = index(top)
        self.ports = defaultdict(list)
        for cell in top["cells"].values():
            kind = cell["type"]
            if kind in ("$memwr_v2", "$memrd_v2"):
                name = cell["parameters"]["MEMID"].lstrip("\\")
                self.ports[name, kind].append(cell)

    def root(self, bit):
        seen = set()
        while (d := self.drivers.get(bit)) and d[1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Buffer loop in RAM wiring")
            seen.add(bit)
            bit = d[1]["connections"]["A"][d[2]]
        if bit in self.drivers and not self.drivers[bit]:
            raise ValueError(f"Ambiguous driver on bit {bit}")
        return bit

    def bits(self, name):
        return self.top["netnames"][name]["bits"]

    def wire(self, name):
        return list(map(self.root, self.bits(name)))

    def geometry(self, name, width, depth):
        m = self.top["memories"][name]
        if (m["width"], m["size"], m["start_offset"]) != (width, depth, 0):
            raise ValueError(f"Unexpected geometry for {name}")

    def clock(self, cell, name):
        params = cell["parameters"]
        pins = list(map(self.root, cell["connections"]["CLK"]))
        if (int(params["CLK_POLARITY"], 2) != 1 or int(params.get("CLK_ENABLE", "1"), 2) != 1
                or len(pins) != 1 or type(pins[0]) is not int or pins != self.wire(name)):
            raise ValueError(f"Unexpected clock or polarity for {name}")

    def stack(self, clock):
        self.geometry(STACK, 39, 8)
        writer, = self.ports[STACK, "$memwr_v2"]
        reader, = self.ports[STACK, "$memrd_v2"]
        self.clock(writer, clock)
        pins = reader["connections"]
        if (int(reader["parameters"]["CLK_ENABLE"], 2)
                or list(map(self.root, pins["EN"])) != ["1"] or len(pins["DATA"]) != 39):
            raise ValueError("Expected one unconditional asynchronous stack read")
        scope = STACK.rsplit(".", 1)[0]
        for cell, signal in ((reader, "stack_rd_idx"), (writer, "stack_wr_idx")):
            addr = list(map(self.root, cell["connections"]["ADDR"]))
            verify_address(addr, self.wire(f"{scope}.{signal}"), 8)
        return pins["DATA"]

    def leaves(self, pairs):
        leaves = {}
        for key, item in pairs.items():
            if item.writers:
                # Bind named writers. The flattened rf[0:31] vector starts with row 31.
                pins = []
                for writer in item.writers:
                    name = "$driver$" + writer
                    cell = self.top["cells"][name]
                    self.clock(cell, item.clock)
                    q = cell["connections"]["Q"]
                    if (cell["type"] not in FF or len(q) * len(item.writers) != len(item.lanes)
                            or any(not self.drivers.get(bit) or self.drivers[bit][0] != name for bit in q)):
                        raise ValueError(f"Unexpected register driver {name}")
                    pins.extend(q)
            else:
                pins = self.stack(item.clock)
            for i, bit in enumerate(pins):
                if bit in leaves or type(bit) is not int:
                    raise ValueError("Overlapping or constant RAM source")
                # Each asynchronous stack read bit can come from any of eight rows.
                leaves[bit] = {(key, j) for j in range(i, len(item.lanes), len(pins))}
        return leaves

    def check_support(self, pairs):
        leaves = self.leaves(pairs)

        @cache
        def visit(bit):
            bit = self.root(bit)
            if bit in leaves:
                return leaves[bit]
            if isinstance(bit, str):
                return set()
            if not self.drivers.get(bit):
                raise ValueError(f"Unbound RAM input bit {bit}")
            _, cell, i = self.drivers[bit]
            kind, p = cell["type"], cell["connections"]
            if any(isinstance(self.root(b), str) for b in p.get("S", [])):
                raise ValueError(f"Static selector in {kind}")
            sources = data_inputs(kind, p, i)
            if kind == "$and" and any(self.root(b) == "0" for b in sources):
                return set()
            return set().union(*(visit(b) for b in sources))

        actual = {key: [0] * len(item.lanes) for key, item in pairs.items()}
        for ram in (CFG, DMEM):
            for lane, bit in enumerate(self.wire(ram.scope + "wdata_i")):
                for key, i in visit(bit):
                    if pairs[key].ram != ram:
                        raise ValueError(f"Source {key[0]} reaches unexpected memory {ram.scope}")
                    actual[key][i] |= 1 << lane
        for key, item in pairs.items():
            for i, mask in enumerate(item.lanes):
                if actual[key][i] != mask:
                    raise ValueError(f"{key[0]} offset {i} reaches {actual[key][i]:#x}, expected {mask:#x}")

    def cut(self, ram):
        name = ram.scope + "mem"
        self.geometry(name, ram.width, ram.depth)
        addr = self.wire(ram.scope + "addr_i")
        inputs = {k: self.bits(ram.scope + k + "_i") for k in ("req", "write", "wmask", "wdata", "addr")}
        widths = {"req": 1, "write": 1, "wmask": ram.width, "wdata": ram.width, "addr": len(addr)}
        if {k: len(p) for k, p in inputs.items()} != widths:
            raise ValueError(f"Unexpected write input widths on {name}")
        if ram == CFG:
            if list(map(self.root, inputs.pop("wmask"))) != ["1"] * ram.width:
                raise ValueError("Expected the configuration mask tied high")
        else:
            for k in (*inputs, "clk"):
                if self.wire(ram.scope + k + "_i") != self.wire("u_otbn.u_dmem." + k + "_i"):
                    raise ValueError(f"Wrapper changed {k} lanes")
        writes = self.ports[name, "$memwr_v2"]
        if len(writes) != ram.width // ram.granule:
            raise ValueError(f"Unexpected port count on {name}")
        outputs = {}
        for cell in writes:
            i = int(cell["parameters"]["PORTID"], 2)
            p = cell["connections"]
            if (i not in range(len(writes)) or f"en{i}" in outputs
                    or len(p["EN"]) != ram.width or len(p["DATA"]) != ram.width):
                raise ValueError(f"Unexpected memory port {i} on {name}")
            self.clock(cell, ram.scope + "clk_i")
            verify_address(list(map(self.root, p["ADDR"])), addr, ram.depth)
            # Other DATA lanes can be X. Their EN bits are proved low.
            outputs[f"en{i}"] = p["EN"]
            outputs[f"d{i}"] = p["DATA"][i * ram.granule:(i + 1) * ram.granule]
        leaves = [b for bits in inputs.values() for b in bits]
        roots = [b for bits in outputs.values() for b in bits]
        if len(set(leaves)) != len(leaves) or any(type(b) is not int for b in leaves):
            raise ValueError(f"Aliased or constant inputs on {name}")
        cells, extra = cone(self.drivers, set(leaves), roots, None)
        if extra:
            raise ValueError(f"Unexpected registers within {name}")
        return module(cells, inputs, outputs)


def prove(tmp, yosys, ram, cut):
    (tmp / "cut.json").write_text(json.dumps({"modules": {"gate": cut}}))
    inputs, outputs, checks = [], [], []
    for name, p in cut["ports"].items():
        decl = f"[{len(p['bits']) - 1}:0] {name}"
        if p["direction"] == "input":
            inputs.append("input " + decl)
        else:
            outputs.append("wire " + decl + ";")
    for i in range(ram.width // ram.granule):
        lo = i * ram.granule
        span = f"[{lo + ram.granule - 1}:{lo}]"
        mask = "1'b1" if ram == CFG else f"(&wmask{span})"
        enables = ((1 << ram.granule) - 1) << lo
        checks.append(f"(en{i} == ((req & write & {mask}) ? {ram.width}'h{enables:x} : 0))")
        checks.append(f"(d{i} == wdata{span})")
    lines = ["module check(" + ", ".join(inputs) + ", output ok);", *outputs,
             "gate dut(" + ", ".join(f".{k}({k})" for k in cut["ports"]) + ");",
             "assign ok = " + " && ".join(checks) + ";", "endmodule"]
    (tmp / "check.sv").write_text("\n".join(lines) + "\n")
    script = ("read_json cut.json; read_verilog -sv check.sv; hierarchy -check -top check; "
              "flatten; proc; opt; techmap; opt; check -assert; sat -verify -prove ok 1")
    subprocess.run([yosys, "-qp", script], cwd=tmp, check=True, timeout=60)


def verify(args):
    pairs = inventory()
    with args.net.open() as stream:
        net = Net(json.load(stream)["modules"][TOP])
    net.check_support(pairs)
    with TemporaryDirectory() as folder:
        for ram in (DMEM, CFG):
            prove(Path(folder), args.yosys, ram, net.cut(ram))
    if args.csv:
        export(args.csv)
    total = sum(len(item.lanes) * item.ram.width for item in pairs.values())
    positives = sum(mask.bit_count() for item in pairs.values() for mask in item.lanes)
    print(json.dumps({"pairs": len(pairs), "positive": positives, "negative": total - positives,
                      "write_ports": sum(r.width // r.granule for r in (DMEM, CFG)),
                      "addr": "matched", "sat_data_en": "proved"}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, required=True, help="Flattened Earlgrey Yosys-Slang JSON")
    parser.add_argument("--csv", type=Path, help="Export port masks after verification")
    parser.add_argument("--yosys", default="yosys")
    verify(parser.parse_args())
