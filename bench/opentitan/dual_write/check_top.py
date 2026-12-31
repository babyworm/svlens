"""Check independent dual-write labels against flattened Earlgrey with Yosys."""

import argparse
import json
import subprocess
import sys
from functools import cache
from itertools import count
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.dual_write.labels import export, inventory, target
from bench.opentitan.hold_flash.flash import TOP, cone, module
from bench.opentitan.masked_ram.check_top import Net, verify_address
from bench.opentitan.ram_read.labels import ports


def writers(net, port):
    """Bind by actual ADDR and clock wires. RAM write IDs are not stable."""
    name = port.scope + "mem"
    scope = port.scope + port.prefix
    net.geometry(name, port.width, port.depth)
    addr, data = net.wire(scope + "addr_i"), net.wire(scope + "wdata_i")
    result = []
    for cell in net.ports[name, "$memwr_v2"]:
        pins = cell["connections"]
        actual = list(map(net.root, pins["ADDR"]))
        if actual != addr:
            continue
        verify_address(actual, addr, port.depth)
        net.clock(cell, port.clock)
        if len(pins["DATA"]) != port.width or len(pins["EN"]) != port.width:
            raise ValueError(f"Malformed memory port at {scope}")
        live = [i for i, b in enumerate(pins["DATA"]) if b != "x"]
        if not live or any(net.root(pins["DATA"][i]) != data[i] for i in live):
            raise ValueError(f"Changed DATA wiring at {scope}")
        result.append((live, pins["EN"]))
    if sorted(i for live, _ in result for i in live) != list(range(port.width)):
        raise ValueError(f"Overlapping or missing writer at {scope}")
    return result


def bind_all(net, selected):
    """Require each physical writer to match exactly one RTL write address."""
    bound = {port: writers(net, port) for port in selected}
    for scope in {p.scope for p in selected}:
        addresses = [net.wire(scope + p.prefix + "addr_i") for p in selected if p.scope == scope]
        for cell in net.ports[scope + "mem", "$memwr_v2"]:
            actual = list(map(net.root, cell["connections"]["ADDR"]))
            if addresses.count(actual) != 1:
                raise ValueError(f"Unmatched or ambiguous RAM writer in {scope}")
    return bound


def extract(net, port, leaves, memories, primary, groups):
    """Retain independent Q bits and the two upstream FIFO read selectors."""
    scope = port.scope + port.prefix
    ports_out = {k: net.bits(scope + k + "_i") for k in ("req", "write", "addr", "wdata", "wmask")}
    for j, (_, enable) in enumerate(groups):
        ports_out[f"en{j}"] = enable
    roots = [b for v in ports_out.values() for b in v]
    cells, _ = cone(net.drivers, leaves, roots, None)

    def used(cut):
        return set(roots) | {b for c in cut.values() for k, d in c["port_directions"].items()
                             if d == "input" for b in c["connections"][k]}

    readers = dict(memories[b] for b in used(cells) if b in memories)
    for c in readers.values():
        roots.extend(c["connections"]["ADDR"])
    cells, registers = cone(net.drivers, leaves, roots, None)
    sources, origins = {}, {}
    for b in registers:
        name, cell, _ = net.drivers[b]
        if not name.startswith("$driver$"):
            raise ValueError(f"Unidentified FF {name}")
        key = TOP + "." + name.removeprefix("$driver$")
        sources[key] = cell["connections"]["Q"]
    for key, pins in sources.items():
        for i, bit in enumerate(pins):
            origins[bit] = {(key, i)}
    # Replace just the asynchronous FIFO read by a mux over four free words.
    # All four words must have equal masks, so row reversal cannot alter scores.
    fresh = count(max(max(net.drivers), max(primary)) + 1)
    for name, cell in readers.items():
        p, params = cell["connections"], cell["parameters"]
        mem = params["MEMID"].lstrip("\\")
        width = len(p["DATA"])
        net.geometry(mem, width, 4)
        if (not mem.endswith(".storage") or len(p["ADDR"]) != 2
                or int(params["CLK_ENABLE"], 2) or p["EN"] != ["1"]):
            raise ValueError(f"Unexpected upstream memory {mem}")
        key = TOP + "." + mem.removesuffix(".storage") + ".g_storage_mux.storage"
        words = sources[key] = [next(fresh) for _ in range(4 * width)]
        for i, bit in enumerate(p["DATA"]):
            origins[bit] = {(key, i + row * width) for row in range(4)}
        cells[name] = {"type": "$bmux", "parameters": {"WIDTH": f"{width:032b}", "S_WIDTH": f"{2:032b}"},
                       "port_directions": {"A": "input", "S": "input", "Y": "output"},
                       "connections": {"A": words, "S": p["ADDR"], "Y": p["DATA"]}}
    inputs = sorted(used(cells) & primary)
    if inputs:
        sources["primary"] = inputs
    sources = dict(sorted(sources.items()))
    src = [b for pins in sources.values() for b in pins]
    if len(set(src)) != len(src) or any(type(b) is not int for b in src):
        raise ValueError("Overlapping or constant Q bits")
    return module(cells, {"src": src}, ports_out), origins, {k: len(v) for k, v in sources.items()}


def check_wires(net, port, origins, expected):
    """Follow payload operands. A mux select is a separate control input."""
    @cache
    def visit(bit):
        bit = net.root(bit)
        if bit in origins:
            return origins[bit]
        if isinstance(bit, str):
            return set()
        _, cell, i = net.drivers[bit]
        kind, pins = cell["type"], cell["connections"]
        if kind in ("$mux", "$bwmux"):
            sel = net.root(pins["S"][i if kind == "$bwmux" else 0])
            source = [pins["A"][i], pins["B"][i]]
            if sel in ("0", "1"):
                source = [source[int(sel)]]
        elif kind == "$pmux":
            source = [pins["A"][i], *pins["B"][i::len(pins["Y"])]]
        elif kind == "$not":
            source = [pins["A"][i]]
        elif kind == "$reduce_xor":
            source = pins["A"]
        elif kind == "$and":
            source = [pins["A"][i], pins["B"][i]]
            if "0" in map(net.root, source):
                return set()
        else:
            raise ValueError(f"Unexpected {kind} on a direct operand path")
        return set().union(*(visit(x) for x in source))

    paths = [("wdata", "data")]
    if port.prefix == "a_":
        paths.append(("addr", "wired_address"))
    for signal, field in paths:
        for lane, b in enumerate(net.bits(port.scope + port.prefix + signal + "_i")):
            want = {(key, i) for key, pair in expected.items() for i, pin in enumerate(pair.pins)
                    if getattr(pin, field) & (1 << lane)}
            if visit(b) != want:
                raise ValueError(f"Changed {signal} column {lane} at {target(port)}")


def miter(port, sizes, groups, expected):
    width, aw = port.width, (port.depth - 1).bit_length()
    bits = sum(sizes.values())
    lines = [f"module writer(input [{bits-1}:0] src, output [{width-1}:0] data,",
             f"              output [{aw-1}:0] addr, output en, ok);",
             f"wire [{width-1}:0] mask;", "wire req, wr;"]
    args = [".src(src)", ".wdata(data)", ".addr(addr)", ".wmask(mask)", ".req(req)", ".write(wr)"]
    checks = ["&mask"]
    for i, (cols, _) in enumerate(groups):
        lines.append(f"wire [{width-1}:0] en{i};")
        args.append(f".en{i}(en{i})")
        mask = sum(1 << j for j in cols)
        checks.append(f"(en{i} == (en ? {width}'h{mask:x} : '0))")
    lines += ["gate dut(" + ", ".join(args) + ");", "assign en = req & wr;",
              "assign ok = " + " && ".join(checks) + ";", "endmodule",
              f"module check(input [{bits-1}:0] src, delta, input [{len(sizes)-1}:0] pick, output changed, ok);",
              f"wire [{width-1}:0] da, db;", f"wire [{aw-1}:0] aa, ab;", "wire ea, eb, okb;",
              f"wire [{bits-1}:0] alt;"]
    tests = ["sat -verify -prove ok 1"]
    lo = 0
    for i, (name, size) in enumerate(sizes.items()):
        part = f"[{lo+size-1}:{lo}]"
        lines.append(f"assign alt{part} = pick[{i}] ? delta{part} : src{part};")
        action = "-falsify" if name in expected and expected[name].active else "-verify"
        tests.append(f"sat {action} -set pick {1 << i} -prove changed 0")
        lo += size
    lines += ["writer a(src, da, aa, ea, ok);", "writer b(alt, db, ab, eb, okb);",
              "assign changed = (ea != eb) || (ea && eb && ((aa != ab) || (da != db)));",
              "endmodule"]
    return "\n".join(lines), "; ".join(tests)


def prove(tmp, args, net, port, leaves, memories, primary, groups):
    expected = {src: item for (src, dst), item in inventory().items() if dst == target(port)}
    design, origins, sizes = extract(net, port, leaves, memories, primary, groups)
    if {k: v for k, v in sizes.items() if k != "primary"} != {k: p.size for k, p in expected.items()}:
        raise ValueError(f"FF names or widths changed at {target(port)}")
    check_wires(net, port, origins, expected)
    spec, tests = miter(port, sizes, groups, expected)
    (tmp / "gate.json").write_text(json.dumps({"modules": {"gate": design}}))
    (tmp / "check.sv").write_text(spec)
    for mode in ("zero", "one"):
        script = ("read_json gate.json; read_verilog -sv check.sv; design -save original; "
                  f"hierarchy -check -top check; flatten; proc; setundef -{mode}; opt; "
                  f"techmap; opt; check -assert; {tests}")
        if args.z3:
            script += ("; design -load original; hierarchy -check -top writer; flatten; proc; "
                       f"setundef -{mode}; opt; techmap; opt; aigmap; opt_clean; write_json -noscopeinfo logic.json")
        subprocess.run([args.yosys, "-qp", script], cwd=tmp, check=True, timeout=180)
        if args.z3:
            from bench.opentitan.dual_write.support import verify_bits
            verify_bits(tmp / "logic.json", args.z3, sizes, expected)


def verify(args):
    with args.net.open() as stream:
        net = Net(json.load(stream)["modules"][TOP])
    selected = [p for p in ports() if p.prefix]
    actual = {name for name, m in net.top["memories"].items() if m["size"] > 256
              and len(net.ports[name, "$memrd_v2"]) == 2 and net.ports[name, "$memwr_v2"]}
    if actual != {p.scope + "mem" for p in selected}:
        raise ValueError("Unexpected dual-port RAM population")
    primary = {b for p in net.top["ports"].values() if p["direction"] == "input" for b in p["bits"]
               if type(b) is int}
    memories = {b: (name, c) for name, c in net.top["cells"].items() if c["type"] == "$memrd_v2"
                for b in c["connections"]["DATA"] if type(b) is int}
    leaves = primary | set(memories)
    with TemporaryDirectory() as directory:
        for port, groups in bind_all(net, selected).items():
            prove(Path(directory), args, net, port, leaves, memories, primary, groups)
    if args.csv:
        export(args.csv)
    pairs = inventory()
    print(json.dumps({"writers": len(selected), "pairs": len(pairs), "active": sum(v.active for v in pairs.values()),
                      "source_bits": sum(v.size for v in pairs.values()), "z3": bool(args.z3)}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, required=True, help="Flattened Yosys-Slang netlist")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--z3", nargs="?", const="z3", help="Also verify every single-bit label")
    parser.add_argument("--csv", type=Path)
    verify(parser.parse_args())
