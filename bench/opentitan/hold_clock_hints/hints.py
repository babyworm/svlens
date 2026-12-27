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

    def follows(bit, port):
        seen = set()
        while bit != port:
            if bit in seen or not drivers.get(bit):
                return False
            seen.add(bit)
            _, cell, lane = drivers[bit]
            if cell["type"] != "$buf":
                return False
            bit = cell["connections"]["A"][lane]
        return True

    inputs = {k: bits("u_reg." + k) for k in ("reg_we", "reg_addr", "reg_wdata", "reg_error")}
    inputs["idle"] = bits("idle_i")
    outputs = {}
    lanes = []
    for i, ep in enumerate(("aes", "hmac", "kmac", "otbn")):
        source = f"u_{ep}.idle_o"
        require(follows(inputs["idle"][i], top["netnames"][source]["bits"][0]), "Unexpected idle pin " + source)
        sync = f"u_clk_main_{ep}_hint_sync."
        paths = {
            "hint": f"u_reg.u_clk_hints_clk_main_{ep}_hint.q",
            "first": sync + "u_sync_1.q_o",
            "second": sync + "u_sync_2.q_o",
            "status": f"u_reg.u_clk_hints_status_clk_main_{ep}_val.q",
        }
        lanes.append((f"{TOP}.{source}", i, f"{TOP}.u_clkmgr_aon." + paths["status"]))
        for role, path in paths.items():
            main = role in ("first", "second")
            clk, rst = ("clk_main_i", "rst_main_ni") if main else ("clk_i", "rst_ni")
            bit, = bits(path)
            _, cell, _ = drivers[bit]
            pins, params = cell["connections"], cell["parameters"]
            require(cell["type"] == "$aldff" and pins["Q"] == [bit] and len(pins["D"]) == 1
                    and int(params["CLK_POLARITY"], 2) == 1 and int(params["ALOAD_POLARITY"], 2) == 0
                    and follows(pins["CLK"][0], bits(clk)[0]) and follows(pins["ALOAD"][0], bits(rst)[0])
                    and pins["AD"] == ["0" if main else "1"], "Unexpected reset or clock at " + path)
            inputs.setdefault(role + "_q", []).append(bit)
            outputs.setdefault(role + "_d", []).extend(pins["D"])
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Aliased or constant input")
    require(len(inputs["idle"]) == 4 and len(inputs["reg_wdata"]) == 32
            and len(inputs["reg_we"]) == len(inputs["reg_error"]) == 1, "Unexpected port width")
    cells, state = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    require(not state, "Additional state in hint cone")
    return module(cells, inputs, outputs), lanes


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
        "check -assert",
        "opt -full",
        f"{idle} -verify -prove step_ok 1",
        f"{idle} -set hint_q 15 -set first_q 15 -set second_q 15 -verify -prove status_d 15",
    ]
    # No intervening CSR edge is needed to bring the synchronizers
    # through (0,0), (1,0), (1,1). A CSR edge can sample at any point.
    for ticks, first in enumerate((0, 15)):
        commands.append(f"{idle} -set hint_q 15 -set first_q {first} -set second_q 0 "
                        f"-set status_q 15 -set status_d 0 {show} early_{ticks}.json")
    commands.extend([
        (f"{idle} -set hint_q 15 -set first_q 15 -set second_q 15 -set idle 15 "
         f"-set status_q 0 -set status_d 15 {show} late.json"),
        f"sat -set-def-inputs -set hint_q 15 -set hint_d 0 {show} write.json",
    ])
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 2
            and log.count("SAT solving finished - model found:") == 4, "Missing proof or witness")


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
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
        dut, lanes = extract(json.loads(net.read_bytes())["modules"][TOP])
    prove(out, dut)
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("port", "idle_bit", "receiver", "zero_edges", "one_edge", "two_or_more_edges"))
        for lane in lanes:
            writer.writerow((*lane, "D=!idle", "D=!idle", "D=1"))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
