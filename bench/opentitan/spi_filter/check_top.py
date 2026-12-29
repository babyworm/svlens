"""Read the SPI filter D cone from an existing flattened Yosys-Slang netlist."""

import json
import mmap
import re
from array import array
from functools import cache

from bench.opentitan.hold_discovery.discover import enumerate_paths
from bench.opentitan.hold_flash.flash import TOP, module, yosys


def read_drivers(raw):
    # Index just the Q and Y pin lists. Decoding the entire chip into Python
    # objects costs much more memory than the two-bit cone under test.
    start = raw.find(b'      "cells": {')
    end = raw.find(b"\n      }", start)
    nets = raw.find(b'      "netnames": {', end)
    if not 0 < start < end < nets or f'"{TOP}": {{'.encode() not in raw[:start]:
        raise ValueError("Expected a flattened, indented Yosys write_json file")
    offsets = array("Q", [0])
    outputs = re.compile(rb'\n            "(?:Y|Q)": \[ ([^\]]*)\]')
    for match in outputs.finditer(raw, start, end):
        for token in match[1].split(b","):
            if b'"' in token or not token.strip():
                continue
            bit = int(token)
            if len(offsets) <= bit:
                offsets.extend(array("Q", [0]) * max(len(offsets), bit + 1 - len(offsets)))
            if offsets[bit]:
                raise ValueError(f"Duplicate driver on net {bit}")
            offsets[bit] = match.start()

    @cache
    def decode(offset):
        first = raw.rfind(b'\n        "', start, offset)
        last = raw.find(b"\n        }", offset, end)
        if not start < first < offset < last:
            raise ValueError("Unrecognized cell layout")
        (item,) = json.loads(b"{" + raw[first : last + 10] + b"}").items()
        return item

    def driver(bit):
        if not isinstance(bit, int) or bit >= len(offsets) or not offsets[bit]:
            raise ValueError(f"Missing driver on net {bit}")
        return decode(offsets[bit])

    ports = raw.find(b'      "ports": {', 0, start)
    if ports < 0:
        raise ValueError("Missing Earlgrey ports")
    header = json.loads(b"{" + raw[ports:start].rstrip().rstrip(b",") + b"}")
    serial = header["ports"]["dio_in_i"]
    if serial["direction"] != "input":
        raise ValueError("Expected a dedicated SPI input")
    return nets, driver, serial["bits"][4]


def extract(path, checkout, stem, labels):
    sources, sinks, paths = labels
    (dest,) = sinks
    rows = enumerate_paths(checkout)
    names = [r["source"].removeprefix(f"{TOP}.{stem}") for r in rows]
    if set(names) != set(sources) or any(
        r["dest"] != f"{TOP}.{stem}{dest}" or paths[name, dest] != {(0, r["capture_bit"], "data")}
        for name, r in zip(names, rows, strict=True)
    ):
        raise ValueError("The pinned CSR inventory disagrees with the endpoint labels")
    with path.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as raw:
        nets, driver, pad = read_drivers(raw)
        wires = {}
        pattern = re.compile(rb'\n        "' + re.escape(stem.encode()) + rb'([^"\n]+)": \{')
        for match in pattern.finditer(raw, nets):
            key = match[1].decode()
            if key in sources or key.startswith("u_passthrough."):
                end = raw.find(b"\n        }", match.end())
                wires[key] = json.loads(raw[match.end() - 1 : end + 10])["bits"]
        return cone(driver, wires, names, dest, pad)


def cone(driver, wires, names, dest, pad):
    def register(name, width):
        q = wires[name]
        _, cell = driver(q[0])
        pins = cell["connections"]
        if (
            cell["type"] != "$aldff"
            or pins["Q"] != q
            or len(set(q)) != width
            or len(q) != width
            or int(cell["parameters"]["CLK_POLARITY"], 2) != 1
            or int(cell["parameters"]["ALOAD_POLARITY"], 2) != 0
            or pins["AD"] != ["0"] * width
        ):
            raise ValueError(f"Unexpected register at {name}")
        return pins

    def unbuffer(bit, stop=None):
        seen = set()
        while bit != stop:
            _, cell = driver(bit)
            if cell["type"] != "$buf":
                break
            if bit in seen:
                raise ValueError("Loop in filter wiring")
            seen.add(bit)
            pins = cell["connections"]
            bit = pins["A"][pins["Y"].index(bit)]
        return bit

    launch = [register(name, 1)["Q"][0] for name in names]
    receiver = register(dest, 2)
    mux_name, mux = driver(receiver["D"][0])
    m = mux["connections"]
    if mux["type"] != "$mux" or m["Y"] != receiver["D"] or m["A"] != receiver["Q"]:
        raise ValueError("Expected the filter feedback mux")
    shift_name, shift = driver(m["B"][0])
    s = shift["connections"]
    if shift["type"] != "$shiftx" or s["Y"] != m["B"] or s["A"] != wires["u_passthrough.cfg_cmd_filter_i"]:
        raise ValueError("Unexpected indexed part select")
    if len(set(launch)) != 256 or [unbuffer(b) for b in s["A"]] != launch:
        raise ValueError("A filter lane changed between its CSR Q and the selector")

    # Stop at the serial pad and the opcode/counter FFs. Neither the
    # address nor the load enable may introduce a path from a filter FF.
    opcode = register("u_passthrough.opcode", 8)
    count = register("u_passthrough.bitcnt", 6)
    serial = wires["u_passthrough.host_s_i"][0]
    prefix = wires["u_passthrough.opcode_d"][:7]
    if (
        s["B"] != ["0", *prefix, "0"]
        or [unbuffer(b, serial) for b in prefix] != [serial, *opcode["Q"][:6]]
        or unbuffer(serial, pad) != pad
    ):
        raise ValueError("Unexpected address wiring")
    _, test = driver(unbuffer(m["S"][0]))
    cond = test["connections"]
    if (
        m["S"] != wires["u_passthrough.cmd_7th"]
        or test["type"] != "$eq"
        or cond["A"] != count["Q"]
        or cond["B"] != list("011000")  # Counter value six, least significant bit first.
        or any(ff["CLK"] != wires["u_passthrough.clk_i"] for ff in (receiver, opcode, count))
        or any(ff["ALOAD"] != wires["u_passthrough.rst_ni"] for ff in (receiver, opcode, count))
    ):
        raise ValueError("Unexpected SPI capture condition")
    inputs = {"cfg_q": s["A"], "prefix": prefix, "enable": m["S"], "previous": receiver["Q"]}
    return module({shift_name: shift, mux_name: mux}, inputs, {"result": receiver["D"]})


def prove(tmp, cut):
    """Compare the mapped cut to constant slices for every configuration and previous Q."""
    (tmp / "cut.json").write_text(json.dumps({"modules": {"top": cut}}))
    cases = "\n".join(f"7'd{i}: result = cfg_q[{2 * i + 1}:{2 * i}];" for i in range(128))
    (tmp / "reference.sv").write_text(f"""
module reference(input [255:0] cfg_q, input [6:0] prefix, input enable,
                 input [1:0] previous, output logic [1:0] result);
    always_comb if (enable) case (prefix)
        {cases}
    endcase else result = previous;
endmodule
""")
    yosys(
        tmp,
        "cut",
        """
read_json cut.json
check -assert
techmap
opt -full
check -assert
write_json mapped.json
read_verilog -sv reference.sv
proc
miter -equiv -flatten top reference check
hierarchy -top check
opt
sat -verify -prove trigger 0 -timeout 10 check
""",
    )
    return json.loads((tmp / "mapped.json").read_bytes())["modules"]["top"]
