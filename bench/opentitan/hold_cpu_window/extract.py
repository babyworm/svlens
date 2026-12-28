"""Extract only the combinational D pins for the CPU dump enable and its guards."""

import csv
import hashlib
import json
import tempfile
from pathlib import Path

from bench.opentitan.hold_crash_idle.crash_idle import F, R, source_lanes
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

HERE = Path(__file__).resolve().parent
C = "u_clkmgr_aon."
# Each tuple identifies a signal and its asynchronous reset domain.
STATES = {
    "armed": (R + "u_reg.u_cpu_info_ctrl_en.q", "local"),
    "first": (R + "first_reset", "local"),
    "cpu1": (R + "u_cpu_reset_synced.u_sync_1.q_o", "local"),
    "cpu2": (R + "rst_cpu_nq", "local"),
    "ndm1": (R + "u_sync.u_sync_1.q_o", "local"),
    "ndm2": (R + "ndmreset_req_q", "local"),
    "ongoing": (F + "reset_ongoing_q", "power"),
    "ps": (F + "state_q", "power"),
    "cause": (F + "reset_cause_q", "power"),
    "ip": (F + "ip_clk_en_q", "power"),
    "low": (F + "low_power_q", "power"),
    "status": (C + "clk_status", "clock"),
    "on": (C + "en_status_q", "clock"),
    "off": (C + "dis_status_q", "clock"),
    "en1": (C + "u_roots_en_status_sync.u_sync_1.q_o", "clock"),
    "en2": (C + "en_status_d", "clock"),
    "or1": (C + "u_roots_or_sync.u_sync_1.q_o", "clock"),
    "or2": (C + "dis_status_d", "clock"),
    "gate1": (C + "u_main_cg.i_sync.u_sync_1.q_o", "main"),
    "gate2": (C + "u_main_cg.en_o", "main"),
}


def extract(top):
    drivers = index(top)

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Cyclic buffer path")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    def bits(path):
        return top["netnames"][path]["bits"]

    def roots(path):
        return [root(b) for b in bits(path)]

    clocks = roots(C + "clk_i")
    if not clocks == roots(R + "clk_i") == roots(F + "clk_i"):
        raise ValueError("The three controllers no longer share one clock")
    resets = {
        "local": roots(R + "local_rst_n"),
        "clock": roots(C + "rst_ni"),
        "power": roots(F + "rst_ni"),
        "main": roots(C + "rst_main_ni"),
    }
    if resets["main"] != resets["power"]:
        raise ValueError("Unexpected main clock synchronizer reset")
    pins = {}
    outputs = {"capture": bits(R + "u_cpu_info.dump_capture_i"), "dump": bits(R + "dump_capture")}
    for name, (path, domain) in STATES.items():
        clock = roots(C + "clk_main_i") if domain == "main" else clocks
        pins[name] = roots(path)
        width = {"ps": 5, "cause": 2, "on": 2, "off": 2}.get(name, 1)
        if len(pins[name]) != width:
            raise ValueError(f"Wrong width for {path}")
        reset = {"first": 1, "low": 1, "cause": 3}.get(name, 0)
        data = []
        for i, bit in enumerate(pins[name]):
            _, cell, lane = drivers[bit]
            port, params = cell["connections"], cell["parameters"]
            if not (
                cell["type"] == "$aldff"
                and port["Q"][lane] == bit
                and int(params["CLK_POLARITY"], 2)
                and not int(params["ALOAD_POLARITY"], 2)
                and [root(port["CLK"][0])] == clock
                and [root(port["ALOAD"][0])] == resets[domain]
                and port["AD"][lane] == str((reset >> i) & 1)
            ):
                raise ValueError(f"Unexpected FF loading {path}")
            data.append(port["D"][lane])
        outputs[name + "_d"] = data
    pins["ndm"] = roots("u_dm_top.ndmreset_o")
    for name, launch in (("ndm1", "ndm"), ("ndm2", "ndm1"), ("gate1", "ip"), ("gate2", "gate1")):
        if [root(b) for b in outputs[name + "_d"]] != pins[launch]:
            raise ValueError(f"Unexpected input to {name}")
    pins["hint"] = bits(F + "low_power_entry_i")
    for name in ("io", "io_div2", "io_div4", "usb"):
        pins[name] = roots(C + "clk_" + name + "_en")
    for name in (
        "req_pwrup_i",
        "ack_pwrdn_i",
        "main_pd_ni",
        "reset_reqs_i",
        "pwr_rst_i",
        "otp_done_i",
        "otp_idle_i",
        "lc_done",
        "lc_idle_i",
        "flash_idle_i",
        "rom_ctrl_done_i",
        "rom_ctrl_good_i",
    ):
        pins[name] = bits(F + name)
    for name in ("reg_we", "reg_addr", "reg_error", "reg_wdata", "cpu_regwen_qs"):
        pins[name] = bits(R + "u_reg." + name)
    pins["cpu_up"] = [root(outputs["cpu1_d"][0])]
    inputs = [bit for word in pins.values() for bit in word]
    if len(inputs) != len(set(inputs)) or not all(isinstance(b, int) for b in inputs):
        raise ValueError("Aliased or non-signal input")
    cells, extra = cone(drivers, set(inputs), [b for word in outputs.values() for b in word], None)
    if extra:
        raise ValueError("Unexpected register outside the selected guard state")
    lanes = source_lanes(top, drivers, root, bits(R + "u_cpu_info.dump_i"))
    with (HERE.parent / "hold_crash_idle/lanes.csv").open() as stream:
        if [{k: str(v) for k, v in row.items()} for row in lanes] != list(csv.DictReader(stream)):
            raise ValueError("Changed CPU dump slot mapping")
    return module(cells, pins, outputs)


def generate(out, net=None):
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        path = HERE.parent / name
        if str(path) not in files or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Missing or changed pinned RTL: {name}")
    with tempfile.TemporaryDirectory(dir=out) as folder:
        if net is None:
            work = Path(folder)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(
                work,
                "elab",
                f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                "flatten\nwrite_json -noscopeinfo net.json\n",
            )
            net = work / "net.json"
        logic = extract(json.loads(net.read_bytes())["modules"][TOP])
    (out / "cone.json").write_text(json.dumps({"modules": {"dut": logic}}))
