"""Bind Earlgrey RAM read ports by address and prove each registered D input."""

import argparse
import json
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.hold_flash.flash import TOP, cone, module
from bench.opentitan.masked_ram.check_top import Net, verify_address
from bench.opentitan.ram_read.labels import export, inventory, ports


def bind_reader(net, port):
    """Match A and B by wiring, independent of the order in the netlist."""
    name = port.scope + "mem"
    net.geometry(name, port.width, port.depth)
    addr = net.wire(port.scope + port.prefix + "addr_i")
    readers = net.ports[name, "$memrd_v2"]
    if len(readers) != (2 if port.prefix else 1):
        raise ValueError(f"Unexpected number of readers for {name}")
    matches = [c for c in readers if list(map(net.root, c["connections"]["ADDR"])) == addr]
    if len(matches) != 1:
        raise ValueError(f"Expected one reader for {port.capture}")
    reader = matches[0]
    pins, params = reader["connections"], reader["parameters"]
    verify_address(list(map(net.root, pins["ADDR"])), addr, port.depth)
    if (int(params["CLK_ENABLE"], 2) or list(map(net.root, pins["EN"])) != ["1"]
            or len(pins["DATA"]) != port.width):
        raise ValueError(f"Expected a full-width asynchronous read before {port.capture}")
    return pins


def extract(net, port, reader):
    q = net.wire(port.capture)
    _, cell, _ = net.drivers[q[0]]
    pins = cell["connections"]
    if (cell["type"] != "$dff" or pins["Q"] != q or len(q) != port.width
            or len(pins["D"]) != port.width):
        raise ValueError(f"Expected a single unreset output DFF for {port.capture}")
    net.clock(cell, port.clock)
    inputs = {"selected": reader["DATA"], "previous": q}
    for signal in ("req", "write"):
        bits = net.bits(port.scope + port.prefix + signal + "_i")
        if len(bits) != 1:
            raise ValueError(f"Unexpected {signal} width on {port.capture}")
        inputs[signal] = bits
    leaves = [b for values in inputs.values() for b in values]
    if len(set(leaves)) != len(leaves) or any(type(b) is not int for b in leaves):
        raise ValueError(f"Aliased read inputs for {port.capture}")
    cells, extra = cone(net.drivers, set(leaves), pins["D"], None)
    if extra:
        raise ValueError(f"Unexpected FF in read mux for {port.capture}")
    return module(cells, inputs, {"d": pins["D"]})


def prove(tmp, yosys, width, cut):
    (tmp / "cut.json").write_text(json.dumps({"modules": {"gate": cut}}))
    (tmp / "check.sv").write_text(f"""module check(input [{width-1}:0] selected, previous,
             input req, write, output ok);
wire [{width-1}:0] d;
gate dut(.req(req), .write(write), .selected(selected), .previous(previous), .d(d));
assign ok = d == ((req & ~write) ? selected : previous);
endmodule
""")
    script = ("read_json cut.json; read_verilog -sv check.sv; hierarchy -check -top check; "
              "flatten; proc; opt; techmap; opt; check -assert; sat -verify -prove ok 1")
    subprocess.run([yosys, "-qp", script], cwd=tmp, check=True, timeout=60)


def verify(args):
    with args.net.open() as stream:
        net = Net(json.load(stream)["modules"][TOP])
    expected = {p.scope + "mem" for p in ports()}
    actual = {name for name, m in net.top["memories"].items()
              if m["size"] > 256 and net.ports.get((name, "$memwr_v2"))}
    if actual != expected:
        raise ValueError(f"Deep RAM population differs at {sorted(actual ^ expected)}")
    address_bits = 0
    bound = set()
    with TemporaryDirectory() as folder:
        for p in ports():
            reader = bind_reader(net, p)
            key = tuple(reader["DATA"])
            if key in bound:
                raise ValueError(f"Read port bound twice at {p.capture}")
            bound.add(key)
            address_bits += len(reader["ADDR"])
            prove(Path(folder), args.yosys, p.width, extract(net, p, reader))
    if args.csv:
        export(args.csv)
    print(json.dumps({"memories": len(expected), "read_ports": len(bound), "writer_pairs": len(inventory()),
                      "address_bits_matched": address_bits, "d_bits_proved": sum(p.width for p in ports())}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, required=True, help="Flattened Earlgrey Yosys-Slang JSON")
    parser.add_argument("--csv", type=Path, help="Export per-column labels after verification")
    parser.add_argument("--yosys", default="yosys")
    verify(parser.parse_args())
