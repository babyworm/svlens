"""Prove each flash bank's write pins against named FF outputs on flattened Earlgrey."""

import argparse
import json
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.flash_write.labels import BANKS, FIFO, export, inventory, targets
from bench.opentitan.hold_flash.flash import FF, TOP, cone, module
from bench.opentitan.masked_ram.check_top import Net, verify_address

INPUTS = {
    "fifo": (FIFO + "storage", 202), "rp": (FIFO + "fifo_rptr", 2), "wp": (FIFO + "fifo_wptr", 2),
    "rd": ("rd_data_q", 76), "state": ("st_q", 3), "indexcnt": ("index_cnt", 32),
    "timecnt": ("time_cnt", 32), "indexlim": ("index_limit_q", 32), "timelim": ("time_limit_q", 32),
    "fifo_reset": (FIFO + "under_rst", 1), "pending": ("prog_pend_q", 1), "suspend": ("erase_suspend_req_i", 1),
}


def sources(net, bank):
    inputs = {}
    for key, (signal, width) in INPUTS.items():
        bits = net.wire(bank + signal)
        if len(bits) != width:
            raise ValueError(f"Unexpected width for {bank}{signal}")
        inputs[key] = bits
        if key == "suspend":
            continue
        for i, bit in enumerate(bits):
            name, cell, lane = net.drivers[bit]
            suffix = signal if key != "fifo" else signal + f"[{i // 101}]"
            if (not name.endswith("$driver$" + bank.split(".u_flash.")[1] + suffix)
                    or cell["type"] not in FF or lane != i % 101 or cell["connections"]["Q"][lane] != bit):
                raise ValueError(f"Unexpected source for {bank}{signal} offset {i}")
            net.clock(cell, bank + "clk_i")
    return inputs


def extract(net, bank):
    inputs, outputs = sources(net, bank), {}
    for k, (scope, _, width, depth, offset) in enumerate(targets(bank)):
        name = scope + "mem"
        net.geometry(name, width, depth)
        writer, = net.ports[name, "$memwr_v2"]
        p = writer["connections"]
        net.clock(writer, scope + "clk_i")
        if (int(writer["parameters"]["PORTID"], 2) != 0 or len(p["EN"]) != width
                or net.wire(scope + "clk_i") != net.wire(bank + "clk_i")
                or net.wire(scope + "write_i") != net.wire(bank + "mem_wr")
                or net.wire(scope + "wmask_i") != ["1"] * width):
            raise ValueError(f"Expected one full-word write port on {name}")
        addr = net.wire(scope + "addr_i")
        verify_address(list(map(net.root, p["ADDR"])), addr, depth)
        if addr != net.wire(bank + "mem_addr")[:len(addr)]:
            raise ValueError(f"Wrong address slice for {name}")
        data = net.wire(scope + "wdata_i")
        if (list(map(net.root, p["DATA"])) != data
                or data != net.wire(bank + "mem_wdata")[offset:offset + width]):
            raise ValueError(f"Wrong DATA slice for {name}")
        outputs[f"data{k}"], outputs[f"en{k}"], outputs[f"addr{k}"] = p["DATA"], p["EN"], p["ADDR"]
    leaves = [b for bits in inputs.values() for b in bits]
    if len(set(leaves)) != len(leaves) or any(type(b) is not int for b in leaves):
        raise ValueError("Aliased or constant flash cut inputs")
    roots = [b for bits in outputs.values() for b in bits]
    cells, extra = cone(net.drivers, set(leaves), roots, None)
    if extra:
        raise ValueError(f"Unexpected state in {bank} RAM fan-in")
    return module(cells, inputs, outputs)


def prove(tmp, yosys, bank, cut):
    (tmp / "cut.json").write_text(json.dumps({"modules": {"gate": cut}}))
    ins = ", ".join(f"input [{w - 1}:0] {k}" for k, (_, w) in INPUTS.items())
    ports = cut["ports"]
    lines = [f"module check({ins}, output ok);"]
    lines.extend(f"wire [{len(v['bits']) - 1}:0] {k};" for k, v in ports.items() if v["direction"] == "output")
    lines.append("gate dut(" + ", ".join(f".{k}({k})" for k in ports) + ");")
    lines.extend([
        "wire [100:0] cmd = (wp == rp) ? 101'd0 : (rp[0] ? fifo[201:101] : fifo[100:0]);",
        "wire [75:0] prog = cmd[75:0] & rd;",
        "wire [15:0] addr = cmd[94:79] + indexcnt[15:0];",
        "wire program_en = (state == 3'd4) && (timecnt < 32'd50);",
        "wire erase_en = (state == 3'd5) && !suspend && ((indexcnt < indexlim) || (timecnt < timelim));",
        "wire write_en = program_en || erase_en;",
    ])
    checks = []
    for k, (_, info, width, depth, offset) in enumerate(targets(bank)):
        sel = "~cmd[78]" if info is None else f"(cmd[78] & (cmd[77:76] == 2'd{info}))"
        ones = f"{width}'h{(1 << width) - 1:x}"
        checks.extend([
            f"(en{k} == ((write_en & {sel}) ? {ones} : 0))",
            f"(addr{k} == addr[{(depth - 1).bit_length() - 1}:0])",
            f"((state != 3'd4) || (data{k} == prog[{offset + width - 1}:{offset}]))",
            f"(!erase_en || (data{k} == {ones}))",
        ])
    lines.extend(["assign ok = " + " &&\n".join(checks) + ";", "endmodule"])
    (tmp / "check.sv").write_text("\n".join(lines) + "\n")
    script = ("read_json cut.json; read_verilog -sv check.sv; hierarchy -check -top check; "
              "flatten; proc; opt; techmap; opt; check -assert; sat -verify -prove ok 1")
    subprocess.run([yosys, "-qp", script], cwd=tmp, check=True, timeout=60)


def verify(args):
    with args.net.open() as stream:
        net = Net(json.load(stream)["modules"][TOP])
    with TemporaryDirectory() as folder:
        for bank in BANKS:
            prove(Path(folder), args.yosys, bank, extract(net, bank))
    if args.csv:
        export(args.csv)
    pairs = inventory()
    data = sum(p.data(i).bit_count() for p in pairs.values() for i in range(p.size))
    address = sum((p.address(i) or 0).bit_count() for p in pairs.values() for i in range(p.size))
    print(json.dumps({"pairs": len(pairs), "data_positive": data, "address_positive": address,
                      "ram_ports": sum(1 for b in BANKS for _ in targets(b)), "sat_data_addr_en": "proved"}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, required=True, help="Flattened Earlgrey Yosys-Slang JSON")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--csv", type=Path, help="Export port masks after verification")
    verify(parser.parse_args())
