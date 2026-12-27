"""Prove USB receiver quiescence and endpoint retention on pinned Earlgrey RTL."""

import argparse
import csv
import hashlib
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

ROOT = "u_usbdev."
PE = "usbdev_impl.u_usb_fs_nb_pe."
RX = PE + "u_usb_fs_rx."
SENDERS = {
    "in_ep": (PE + "u_usb_fs_nb_in_pe.in_ep_current_o", 4),
    "out_ep": (PE + "u_usb_fs_nb_out_pe.out_ep_current_o", 4),
    "frame": ("usbdev_impl.frame_o", 11),
}
J = "-set usb_dp_i 1 -set usb_dn_i 0 -set usb_d_i 1"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def extract(top):
    drivers = index(top)
    nets = {k[len(ROOT):]: v["bits"] for k, v in top["netnames"].items() if k.startswith(ROOT)}

    def stem(bit):
        seen = set()
        while drivers.get(bit):
            _, cell, lane = drivers[bit]
            if cell["type"] != "$buf":
                break
            require(bit not in seen, "Buffer loop")
            seen.add(bit)
            bit = cell["connections"]["A"][lane]
        return bit

    def net(name):
        return [stem(bit) for bit in nets[name]]

    def ff(name, width, system=False):
        q = net(name)
        _, cell, lane = drivers[q[0]]
        pins, params = cell["connections"], cell["parameters"]
        clk, rst = ("clk_i", "rst_ni") if system else ("clk_usb_48mhz_i", "rst_usb_48mhz_ni")
        require(cell["type"] == "$aldff" and lane == 0 and pins["Q"] == q
                and len(q) == len(pins["D"]) == len(pins["AD"]) == width
                and all(b in ("0", "1") for b in pins["AD"])
                and int(params["CLK_POLARITY"], 2) == 1 and int(params["ALOAD_POLARITY"], 2) == 0
                and [stem(b) for b in pins["CLK"]] == net(clk)
                and [stem(b) for b in pins["ALOAD"]] == net(rst),
                f"Unexpected USB register {name}")
        return pins

    def cut(inputs, outputs, external=()):
        leaves = [bit for bits in inputs.values() for bit in bits]
        require(len(set(leaves)) == len(leaves) and all(isinstance(b, int) for b in leaves), "Aliased inputs")
        roots = [bit for bits in outputs.values() for bit in bits]
        require(not set(external).intersection(leaves), "Shared cut input")
        cells, free = cone(drivers, set(leaves).union(external), roots, None)
        inputs["free_bits"] = sorted(free.union(external))
        return module(cells, inputs, outputs)

    inputs, outputs = {}, {"pkt_end_o": net(RX + "pkt_end_o")}
    for pin in ("usb_dp_i", "usb_dn_i", "usb_d_i"):
        inputs[pin] = net("usbdev_impl." + pin)
        require(inputs[pin] == net(RX + pin), f"Unexpected PHY input {pin}")
    for name in ("in", "out"):
        require(net(PE + f"u_usb_fs_nb_{name}_pe.rx_pkt_end_i") == outputs["pkt_end_o"],
                f"Unexpected {name} receiver boundary")

    banks = {
        "line": (RX + "line_state_q", 3), "diff": (RX + "diff_state_q", 3),
        "history": (RX + "line_history_q", 12), "valid": (RX + "packet_valid_q", 1),
        **SENDERS,
    }
    for tag, (name, width) in banks.items():
        pins = ff(name, width)
        inputs[tag + "_q"] = pins["Q"]
        outputs[tag + "_d"] = pins["D"]
        outputs[tag + "_ad"] = pins["AD"]

    receiver = cut(inputs, outputs)

    # The system synchronizer and its delay register carry five events.
    # Only bit 3 is the USB reset event that crosses back to the USB clock.
    link = "usbdev_impl.u_usbdev_linkstate."
    event = {"link_reset": net("usbdev_impl.link_reset_o"), "pulse": net("event_link_reset")}
    require(event["link_reset"] == [net("syncevent.d_i")[3]]
            and event["pulse"] == [net("syncevent.q_o")[3]], "Unexpected USB reset event lane")
    state = []
    event["step"], event["reset_bits"] = [], []
    for name, width in (
        (link + "filter_se0.stored_value_q", 1), (link + "link_rst_state_q", 2),
        ("syncevent.prim_flop_2sync.u_sync_1.q_o", 5), ("syncevent.prim_flop_2sync.u_sync_2.q_o", 5),
        ("syncevent.d_sync_q", 5), ("event_link_reset_q", 1),
    ):
        system = name.startswith("syncevent.")
        pins = ff(name, width, system)
        for pin, bits in (("Q", state), ("D", event["step"]), ("AD", event["reset_bits"])):
            bits.extend([pins[pin][3]] if system else pins[pin])
    events = cut({"state": state, "usb_dp_i": inputs["usb_dp_i"]}, event)

    # Keep the pinflip mux and both synchronizer stages ahead of the RX and SE0 cuts.
    pads = {k: net(k) for k in ("cio_dp_i", "cio_dn_i", "cio_d_i")}
    pads["reg_we"] = nets["u_reg.reg_we"]
    ingress = {"pkt_end_o": outputs["pkt_end_o"], "link_reset_o": event["link_reset"],
               "rx_dp": inputs["usb_dp_i"]}
    iomux = "i_usbdev_iomux."
    timer_reset = top["netnames"]["u_rv_timer.rst_ni"]["bits"]
    require([stem(bit) for bit in timer_reset] == net("rst_ni"), "Unexpected system reset alias")
    for k, name in (("pinflip", iomux + "pinflip"), ("rx_differential_mode", RX + "cfg_rx_differential_i")):
        require(net(name) == net("u_reg.u_phy_config_" + k + ".q"), f"Unexpected USB mode {k}")

    def append(tag, bank, lanes):
        for key, pins, port in (("_q", pads, "Q"), ("_d", ingress, "D"), ("_ad", ingress, "AD")):
            pins.setdefault(tag + key, []).extend(bank[port][i] for i in lanes)

    for field in ("pinflip", "rx_differential_mode"):
        append("cfg", ff("u_reg.u_phy_config_" + field + ".q", 1, system=True), [0])
    previous = pads["cio_d_i"] + pads["cio_dn_i"] + pads["cio_dp_i"]
    for i, tag in enumerate(("first", "second"), start=1):
        bank = ff(iomux + f"cdc_io_to_usb.u_sync_{i}.q_o", 4)
        require([stem(b) for b in bank["D"][1:]] == previous, f"Unexpected I/O stage {i}")
        append(tag, bank, range(1, 4))
        previous = bank["Q"][1:]
    require(previous == [net(iomux + k)[0] for k in ("cio_usb_d", "cio_usb_dn", "cio_usb_dp")],
            "Unexpected synchronizer outputs")
    append("se0", ff(link + "filter_se0.stored_vector_q", 6), range(6))
    # These eleven bits must stay zero. Differential sample history is free
    # because the receiver starts in single-ended mode.
    append("guard", ff(link + "filter_se0.stored_value_q", 1), [0])
    append("guard", ff(link + "link_rst_state_q", 2), range(2))
    append("guard", ff(RX + "line_state_q", 3), [0])
    append("guard", ff(RX + "line_history_q", 12), range(0, 12, 2))
    append("guard", ff(RX + "packet_valid_q", 1), [0])
    csr = {b for k in ("reg_wdata", "reg_error", "reg_addr") for b in nets["u_reg." + k]}
    return {"usb_dut": receiver, "event_dut": events, "ingress_dut": cut(pads, ingress, csr)}


def prove(out, modules):
    (out / "dut.json").write_text(json.dumps({"modules": modules}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    count = len(modules["usb_dut"]["ports"]["free_bits"]["bits"])
    commands = ["read_json dut.json", f"read_verilog -sv -D FREE_BITS={count} miter.sv",
                "hierarchy -check -top miter", "flatten", "setundef -anyseq", "opt -full", "check -assert"]
    rows = []

    def check(name, scope, pins, goal, witness=False):
        trace = name + ".json" if witness else ""
        if witness:
            (out / trace).unlink(missing_ok=True)
            goal += f" -show-inputs -show-outputs -dump_json {trace}"
        else:
            goal += " -verify"
        commands.append(f"sat -set-def-inputs {pins} {goal}")
        rows.append([name, TOP + "." + ROOT + scope, "witness" if witness else "proven", trace])

    check("base", RX[:-1], "-set rst_ni 0", "-prove idle_next 1")
    check("step", RX[:-1], f"-set rst_ni 1 {J} -set idle 1", "-prove idle_next 1 -prove pkt_end_o 0")
    for tag, (name, _) in SENDERS.items():
        check("hold_" + tag, name, "-set rst_ni 1 -set pkt_end_o 0", f"-prove {tag}_hold 1")
    for tag, (name, _) in SENDERS.items():
        check("pending_" + tag, name, f"-set rst_ni 1 {J}", f"-set {tag}_hold 0", True)
    check("reset", "usbdev_impl", "-set rst_ni 0 -set pkt_end_o 0",
          "-set in_ep_hold 0 -set out_ep_hold 0 -set frame_hold 0", True)
    commands.extend(["design -reset", "read_json dut.json", "prep -top event_dut", "check -assert"])
    # Every D retains zero, so either clock can advance alone or both can tick.
    event = "event_link_reset_q"
    check("event_base", event, "", "-prove reset_bits 0")
    check("event_step", event, "-set usb_dp_i 1 -set state 0", "-prove step 0 -prove link_reset 0 -prove pulse 0")
    check("stale_system", event, "-set usb_dp_i 1 -set state 7'b0010000", "-set pulse 1", True)
    check("stale_usb", event, "-set usb_dp_i 1 -set state 7'b0000100", "-set link_reset 1", True)
    (out / "ingress.sv").write_bytes((HERE / "ingress.sv").read_bytes())
    width = len(modules["ingress_dut"]["ports"]["free_bits"]["bits"])
    commands.extend(["design -reset", "read_json dut.json", f"read_verilog -sv -D FREE_BITS={width} ingress.sv",
                     "hierarchy -check -top ingress", "proc", "flatten", "setundef -anyseq", "opt -full", "check -assert"])
    scope = "i_usbdev_iomux"
    phy = "-set cio_dp_i 1 -set cio_dn_i 0 -set cio_d_i 1"
    start = phy + " -set safe 1 -set reg_we 0"
    check("ingress_base", scope, "-set sys_rst_n 0 -set usb_rst_n 0",
          "-prove safe_next 1 -prove first_next 0 -prove second_next 0")
    check("ingress_step", scope, start, "-prove safe_next 1 -prove pkt_end_o 0 -prove link_reset_o 0")
    sample = start + " -set usb_rst_n 1 -set usb_tick 1 -set second_q 0"
    check("first_sample", scope, sample + " -set first_q 0", "-prove rx_dp 0 -prove first_next 5 -prove second_next 0")
    check("second_sample", scope, sample + " -set first_q 5", "-prove rx_dp 0 -prove second_next 5")
    check("write_pinflip", scope, phy + " -set safe 1 -set sys_rst_n 1 -set sys_tick 1",
          "-set pinflip_next 1", True)
    check("stale_filter", scope, phy + " -set reg_we 0 -set cfg_q 0 -set second_q 0 -set usb_rst_n 1 -set usb_tick 1",
          "-set seen_q 0 -set seen_next 1", True)
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 11
            and log.count("SAT solving finished - model found:") == 8, "Missing proof or negative control")
    with (out / "usb_idle.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["case", "scope", "result", "witness"])
        writer.writerows(rows)


def generate(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "usb_idle.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        path, = [Path(f) for f in files if f.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        (work / "earlgrey.f").write_text(FILELIST.read_text())
        yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
              "flatten\nwrite_json -noscopeinfo net.json\n")
        modules = extract(json.loads((work / "net.json").read_bytes())["modules"][TOP])
    prove(out, modules)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    dest = cli.parse_args().output
    generate(dest)
    print((dest / "usb_idle.csv").read_text(), end="")
