# SPDX-License-Identifier: MIT
"""Locate the clock and link equations by connectivity in hold_usb_clocks/dut.v."""

from bench.opentitan.hold_flash.flash import cone, index, module
from bench.opentitan.hold_usb_idle.usb_idle import require


def one(items):
    values = list(items)
    require(len(values) == 1, f"Expected a unique connection, got {values}")
    return values[0]


def project(top):
    drivers = index(top)
    ports = {k: v["bits"] for k, v in top["ports"].items()}
    stops = {b for p in top["ports"].values() if p["direction"] == "input" for b in p["bits"]}
    latches = {b for b, d in drivers.items() if d and d[1]["type"] == "$dlatch"}
    stops.update(latches)

    def cut(bits):
        cells, regs = cone(drivers, stops, bits, None)
        used = set(bits)
        for cell in cells.values():
            for p, wires in cell["connections"].items():
                if cell["port_directions"][p] == "input":
                    used.update(wires)
        return cells, regs | (used & stops)

    def pins(q):
        return drivers[q][1]["connections"]

    def ff(q, clk, rst, default=0):
        _, cell, lane = drivers[q]
        p, cfg = pins(q), cell["parameters"]
        require(cell["type"] == "$adff" and int(cfg["CLK_POLARITY"], 2) == 1
                and int(cfg["ARST_POLARITY"], 2) == 0 and p["CLK"] == [clk] and p["ARST"] == [rst]
                and cfg["ARST_VALUE"][::-1][lane] == str(default), f"Unexpected FF at bit {q}")
        return p["D"][lane]

    def sync(q, clk, rst, default=0):
        return ff(ff(q, clk, rst, default), clk, rst, default)

    def bank(bits, width):
        return list(one({tuple(pins(b)["Q"]) for b in bits if b not in stops and len(pins(b)["Q"]) == width}))

    def port(key):
        return one(ports[key])

    io, main, usb, fast = map(port, ("clk_io_i", "clk_main_i", "clk_usb_i", "clk_fast"))
    sys, local = port("clk_sys"), port("clk_usb")
    ip, rst = port("pwr_clk_o"), port("rst_fast_n")
    ff(ip, fast, rst)
    require(sync(port("clk_main_en"), main, rst) == ip, "Unexpected MAIN enable")

    inputs = {"scan": ports["scanmode_i"], "vbus": [ports["dio_in_i"][13]], "fast": [fast], "raw_usb": [usb]}
    outputs = {"clk_we": ports["clk_we"], "usb_we": ports["usb_we"]}

    def por(name, user, raw):
        reset = one(pins(user)["ARST"])
        origin = one(cut([reset])[1] - stops)
        require(sync(origin, raw, port("rst_slow_ni")) == "1", f"Unexpected {name} POR synchronizer")
        inputs[name + "_por_q"] = [origin]
        outputs[name + "_por"] = [reset]
        return reset

    io_rst = por("io", fast, io)
    div_rst = por("div", port("clk_io_div4_en"), fast)
    usb_rst = por("usb", port("clk_usb_en"), usb)
    fast_d = ff(fast, io, io_rst)
    state = cut([fast_d])[1] - stops - {fast}
    ack = bank(state, 4)
    count = one(state - set(ack))
    require([sync(q, fast, div_rst, (5 >> i) & 1) for i, q in enumerate(ack)] == ports["ast_clk_byp_ack_i"],
            "Unexpected ACK feedback path")
    inputs.update(ack=ack, count=[count])
    outputs.update(fast_d=[fast_d], count_d=[ff(count, io, io_rst)])

    for branch, raw, passed, reset, prefix in (("sys", fast, sys, div_rst, "clk_io_div4"),
                                               ("usb", usb, local, usb_rst, "clk_usb")):
        en, sw = port(prefix + "_en"), port(prefix + "_peri_sw_en")
        require(sync(en, raw, reset) == ip, f"Unexpected {branch} IP request")
        csr = sync(sw, raw, reset)
        gates = cut([passed])[1] & latches
        root = one(q for q in gates if pins(q)["EN"] == [raw])
        peri = one(gates - {root})
        require(all(int(drivers[q][1]["parameters"]["EN_POLARITY"], 2) == 0 for q in gates),
                f"Expected low-phase {branch} gates")
        for name, q in (("en", en), ("sw", sw), ("csr", csr), ("root_q", root), ("peri_q", peri)):
            inputs[f"{branch}_{name}"] = [q]
        outputs[f"{branch}_csr_d"] = [ff(csr, fast, div_rst, 1)]
        outputs[f"{branch}_root_d"] = pins(root)["D"]
        outputs[f"{branch}_peri_d"] = pins(peri)["D"]
        outputs[f"{branch}_root"] = pins(peri)["EN"]
        outputs[f"{branch}_passed"] = [passed]

    ureset, sreset = port("rst_usb_n"), port("rst_sys_n")
    power = port("power")
    power_d = ff(power, local, ureset)
    history = bank(cut([power_d])[1], 6)
    history_d = [ff(q, local, ureset) for q in history]
    second = history_d[0]
    first = ff(second, local, ureset)
    first_d = ff(first, local, ureset)
    require(drivers[first_d][1]["type"] == "$mux", "Missing VBUS override mux")
    override = one(pins(first_d)["S"])
    inputs.update(override_q=[override], first_q=[first], second_q=[second], history_q=history,
                  power_q=[power], link_q=ports["link_q"])
    outputs.update(override_d=[ff(override, sys, sreset)], first_d=[first_d], second_d=[first],
                   history_d=history_d, power_d=[power_d], link_d=[ff(q, local, ureset) for q in ports["link_q"]])
    for src, dst in (("link_q", "first_q"), ("first_q", "second_q")):
        require(len(ports[src]) == 3 and [ff(q, sys, sreset) for q in ports[dst]] == ports[src],
                f"Invalid {dst} copy")
    logic, boundary = cut([b for bits in outputs.values() for b in bits])
    named = [b for bits in inputs.values() for b in bits]
    require(len(set(named)) == len(named), "Aliased inputs")
    inputs["free"] = sorted(boundary - set(named))
    return module(logic, inputs, outputs)
