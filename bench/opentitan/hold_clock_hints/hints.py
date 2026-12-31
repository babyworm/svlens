"""Prove clock-hint startup and settled behavior on the pinned Earlgrey RTL."""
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


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"]["u_clkmgr_aon." + name]["bits"]

    def origin(bit):
        seen = set()
        while drivers.get(bit):
            require(bit not in seen, "Buffer loop")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            if cell["type"] != "$buf":
                break
            bit = cell["connections"]["A"][lane]
        return bit

    def alias(a, b):
        return origin(a) == origin(b)

    inputs = {k: bits("u_reg." + k) for k in ("reg_we", "reg_addr", "reg_wdata", "reg_error")}
    inputs["idle"] = bits("idle_i")
    inputs["gate_req"] = bits("u_main_cg.async_en_i")
    outputs = {}
    require(alias(bits("rst_main_ni")[0], top["netnames"]["u_pwrmgr_aon.rst_ni"]["bits"][0]),
            "Main reset no longer shared with the power manager")
    gate = "u_main_cg.i_sync."
    registers = [("gate_first", gate + "u_sync_1.q_o"), ("gate_second", gate + "u_sync_2.q_o")]
    require(alias(bits("u_main_cg.en_o")[0], bits(gate + "u_sync_2.q_o")[0]), "Unexpected gate enable")
    lanes = []
    senders = []
    for i, ep in enumerate(("aes", "hmac", "kmac", "otbn")):
        source = f"u_{ep}.idle_o"
        require(alias(inputs["idle"][i], top["netnames"][source]["bits"][0]), "Unexpected idle pin " + source)
        sync = f"u_clk_main_{ep}_hint_sync."
        paths = {
            "hint": f"u_reg.u_clk_hints_clk_main_{ep}_hint.q",
            "first": sync + "u_sync_1.q_o",
            "second": sync + "u_sync_2.q_o",
            "status": f"u_reg.u_clk_hints_status_clk_main_{ep}_val.q",
        }
        prefix = f"{TOP}.u_clkmgr_aon."
        case = f"clk_main_{ep}_hint"
        require(alias(bits(case)[0], bits(paths["second"])[0]), "Unexpected hint alias " + case)
        lanes.append((f"{TOP}.{source}", i, prefix + paths["status"]))
        senders.append((prefix + paths["second"], prefix + case, prefix + paths["status"]))
        registers.extend(paths.items())
    for role, path in registers:
        main = role in ("first", "second", "gate_first", "gate_second")
        clk, rst = ("clk_main_i", "rst_main_ni") if main else ("clk_i", "rst_ni")
        bit, = bits(path)
        _, cell, _ = drivers[bit]
        pins, params = cell["connections"], cell["parameters"]
        require(cell["type"] == "$aldff" and pins["Q"] == [bit] and len(pins["D"]) == 1
                and int(params["CLK_POLARITY"], 2) == 1 and int(params["ALOAD_POLARITY"], 2) == 0
                and alias(pins["CLK"][0], bits(clk)[0]) and alias(pins["ALOAD"][0], bits(rst)[0])
                and pins["AD"] == ["0" if main else "1"], "Unexpected reset or clock at " + path)
        inputs.setdefault(role + "_q", []).append(bit)
        outputs.setdefault(role + "_d", []).extend(pins["D"])
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Aliased or constant input")
    require(len(inputs["idle"]) == 4 and len(inputs["reg_wdata"]) == 32
            and len(inputs["reg_we"]) == len(inputs["reg_error"]) == len(inputs["gate_req"]) == 1,
            "Unexpected port width")
    cells, state = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    require(not state, "Additional state in hint cone")
    return module(cells, inputs, outputs), lanes, senders


def prove(out, dut):
    (out / "hints.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["reg_addr"]["bits"])
    idle = "sat -set-def-inputs -set reg_we 0"
    show = "-show-inputs -show-outputs -dump_json"
    commands = [
        "read_json hints.json",
        f"read_verilog -sv -D AW={width} miter.sv",
        "hierarchy -check -top miter",
        "flatten",
        "proc",
        "check -assert",
        "opt -full",
        f"{idle} -verify -prove step_ok 1",
        f"{idle} -set hint_q 15 -set first_q 15 -set second_q 15 -verify -prove status_d 15",
        (f"{idle} -set hint_q 15 -set first_q 0 -set second_q 0 -set gate_first_q 0 "
         "-set gate_second_q 0 -verify -prove invariant 1"),
        f"{idle} -set invariant 1 -verify -prove after_step 1",
        f"{idle} -set invariant 1 -set gate_second_q 1 -verify -prove settled 1",
    ]
    # No intervening CSR edge is needed to bring the synchronizers
    # through (0,0), (1,0), (1,1). A CSR edge can sample at any point.
    for ticks, first in enumerate((0, 15)):
        commands.append(f"{idle} -set hint_q 15 -set first_q {first} -set second_q 0 "
                        f"-set gate_req 1 -set gate_first_q {ticks} -set gate_second_q 0 "
                        f"-set status_q 15 -set status_d 0 {show} early_{ticks}.json")
    commands.extend([
        (f"{idle} -set invariant 1 -set gate_first_q 1 -set gate_second_q 1 -set idle 15 "
         f"-set status_q 0 -set status_d 15 {show} late.json"),
        (f"{idle} -set gate_req 1 -set gate_first_q 1 -set gate_second_q 1 "
         "-set hint_q 15 -set first_q 15 -set second_q 0 "
         f"-set idle 15 {show} no_history.json"),
        f"sat -set-def-inputs -set hint_q 15 -set hint_d 0 {show} write.json",
    ])
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 5
            and log.count("SAT solving finished - model found:") == 5, "Missing proof or witness")


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    (out / "senders.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(file) for file in files if file.endswith("/" + suffix)]
        require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                  "flatten\nwrite_json -noscopeinfo net.json\n")
            net = work / "net.json"
        dut, lanes, senders = extract(json.loads(net.read_bytes())["modules"][TOP])
    prove(out, dut)
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("port", "idle_bit", "receiver", "zero_edges", "one_edge", "two_or_more_edges"))
        for lane in lanes:
            writer.writerow((*lane, "D=!idle", "D=!idle", "D=1"))
    with (out / "senders.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("sender", "q_alias", "receiver", "gate_enabled_after_reset_no_writes"))
        for sender in senders:
            writer.writerow((*sender, "sender_Q=sender_D=status_D=1"))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
