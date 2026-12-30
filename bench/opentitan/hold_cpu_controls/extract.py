"""Extract the power-request controls and verify links to the other three cuts."""

import hashlib
import json
from pathlib import Path

from bench.opentitan.hold_cpu_window import extract as window
from bench.opentitan.hold_dm_idle import dm_idle
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module
from bench.opentitan.hold_straps import straps

HERE = Path(__file__).resolve().parent
A = "u_alert_handler."
P = "u_pwrmgr_aon."
PING = A + "u_ping_timer.state_q"
TIMER = A + "gen_classes[0].u_esc_timer.state_q"
SENDER = A + "gen_esc_sev[3].u_esc_sender.esc_req_q"
HINT = P + "u_reg.u_control_low_power_hint.q"
CLASS_A = A + "u_reg_wrap.u_reg.u_classa_ctrl_en.q"
FAST = P + "i_cdc.i_ext_req_sync.u_sync_"
SLOW = P + "i_cdc.i_slow_ext_req_sync.u_sync_"


def power_cut(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Cyclic control alias")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    def pin(name):
        (bit,) = bits(name)
        value = root(bit)
        if not isinstance(value, int):
            raise TypeError(f"Expected a signal at {name}")
        return value

    for left, right in (
        ("u_rv_timer.rst_ni", A + "rst_ni"),
        ("u_sysrst_ctrl_aon.rst_ni", "u_pinmux_aon.rst_ni"),
        ("u_dm_top.trst_n_muxed", "u_dm_top.dap.trst_ni"),
        (P + "clk_i", P + "i_fsm.clk_i"),
        (P + "rst_ni", P + "i_fsm.rst_ni"),
        (P + "clk_i", straps.PIN + "clk_i"),
    ):
        if pin(left) != pin(right):
            raise ValueError(f"Expected a shared net at {left} and {right}")

    regs = {}
    inputs = {
        "q": [],
        "power_we": [pin(P + "u_reg.reg_we")],
        "alert_we": [pin(A + "u_reg_wrap.u_reg.reg_we")],
    }
    outputs = {
        "d": [],
        "req": bits(P + "i_fsm.reset_reqs_i"),
        "hint": bits(P + "i_fsm.low_power_entry_i"),
        "esc": bits(P + "esc_rst_req"),
        "ping": bits(A + "esc_ping_req"),
    }

    def add(name, width, initial=0, *, slow=False, lanes=None):
        signals = bits(name)
        if len(signals) != width:
            raise ValueError(f"Unexpected width at {name}")
        block = A if name.startswith(A) else P
        clk = pin(block + ("clk_slow_i" if slow else "clk_i"))
        rst = pin(block + ("rst_slow_ni" if slow else "rst_ni"))
        q, d = [], []
        for i in range(width) if lanes is None else lanes:
            bit = root(signals[i])
            _, cell, lane = drivers[bit]
            port, param = cell["connections"], cell["parameters"]
            if not (
                cell["type"] == "$aldff"
                and port["Q"][lane] == bit
                and int(param["CLK_POLARITY"], 2)
                and not int(param["ALOAD_POLARITY"], 2)
                and root(port["CLK"][0]) == clk
                and root(port["ALOAD"][0]) == rst
                and port["AD"][lane] == str((initial >> i) & 1)
            ):
                raise ValueError(f"Unexpected FF loading {name}[{i}]")
            q.append(bit)
            d.append(port["D"][lane])
        if name == PING:
            inputs["ping_q"], outputs["ping_d"] = q, d
        else:
            regs[name] = (len(inputs["q"]), len(q), initial)
            inputs["q"].extend(q)
            outputs["d"].extend(d)

    for i, letter in enumerate("abcd"):
        group = A + f"gen_classes[{i}]."
        add(group + "u_accu.accu_q", 32)
        add(group + "u_esc_timer.cnt_q", 64)
        add(group + "u_esc_timer.state_q", 10, 0b1101000111)
        add(A + f"u_reg_wrap.u_reg.u_class{letter}_ctrl_en.q", 1)
    add(A + "u_reg_wrap.u_reg.u_ping_timer_en.q", 1)
    add(PING, 8, 0b11111000)
    add(SENDER, 1)
    add(P + "u_esc_rx.state_q", 3)
    add(HINT, 1)
    for i in range(2):
        add(P + f"u_reg.u_reset_en_en_{i}.q", 1)
    add(P + "slow_reset_en", 2, slow=True)
    for stage in (1, 2):
        # Only escalation bypasses the slow reset-enable mask.
        add(SLOW + f"{stage}.q_o", 8, slow=True, lanes=[2])
        add(FAST + f"{stage}.q_o", 8, lanes=range(3))

    # Arbitrary transaction, timer and accumulator inputs overapproximate the
    # omitted logic. Both outcomes of the ping consistency check are allowed.
    boundary = set()
    for bank in (P + "u_reg.", A + "u_reg_wrap.u_reg."):
        for port in ("reg_addr", "reg_error", "reg_wdata"):
            boundary.update(bits(bank + port))
    for i in range(4):
        group = A + f"gen_classes[{i}]."
        for port in (
            "u_accu.class_trig_i",
            "u_accu.clr_i",
            "u_esc_timer.timeout_en_i",
            "u_esc_timer.clr_i",
            "u_esc_timer.cnt_ge",
            "u_esc_timer.esc_map_i",
            "u_esc_timer.esc_en_i",
        ):
            boundary.update(bits(group + port))
    for port in (
        "id_to_ping",
        "wait_ge",
        "timeout_ge",
        "ping_ok",
        "id_vld",
        "lfsr_state",
    ):
        boundary.update(bits(A + "u_ping_timer." + port))
    boundary.update(bits(P + "i_cdc.slow_cdc_sync"))
    fixed = [b for word in inputs.values() for b in word]
    if (
        len(fixed) != len(set(fixed))
        or set(fixed) & boundary
        or len(inputs["q"]) != 446
    ):
        raise ValueError("Unexpected control input alias or width")
    targets = [b for word in outputs.values() for b in word]
    cells, extra = cone(drivers, set(fixed) | boundary, targets, None)
    used = {
        b
        for c in cells.values()
        for port, direction in c["port_directions"].items()
        if direction == "input"
        for b in c["connections"][port]
    }
    inputs["side"] = sorted(extra | {b for b in boundary & used if isinstance(b, int)})
    return module(cells, inputs, outputs), regs


def generate(net, out):
    files = set(FILELIST.read_text().splitlines())
    for directory in (HERE, window.HERE, dm_idle.HERE, straps.HERE):
        for line in (directory / "sources.sha256").read_text().splitlines():
            digest, name = line.split()
            path = HERE.parent / name
            if (
                str(path) not in files
                or hashlib.sha256(path.read_bytes()).hexdigest() != digest
            ):
                raise ValueError(f"Missing or changed pinned RTL: {name}")

    def write(name, modules):
        (out / name).write_text(json.dumps({"modules": modules}))

    with net.open("rb") as stream:
        top = json.load(stream)["modules"][TOP]
    power, regs = power_cut(top)
    write("power.json", {"power": power})
    write("cpu.json", {"dut": window.extract(top)})
    modules, endpoints = straps.extract(top)
    if [name.startswith(straps.TAPS[0]) for name, _, _ in endpoints] != [True] * 13 + [
        False
    ] * 13:
        raise ValueError("Unexpected RV TAP load order")
    write("taps.json", modules)
    banks, _, _ = dm_idle.extract(top)
    write("bank.json", {name: banks[name] for name in ("bank", "request_path")})
    return regs, len(power["ports"]["side"]["bits"])
