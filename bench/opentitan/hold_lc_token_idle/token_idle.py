"""Check LC register retention and the Flash RMA control path on pinned Earlgrey."""
import argparse
import hashlib
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

LC = "u_lc_ctrl."
FSM = LC + "u_lc_ctrl_fsm."
FLASH = "u_flash_ctrl.u_flash_hw_if."
SYNC = FLASH + "u_sync_rma_req.gen_flops.u_prim_flop_2sync."


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit):
            _, c, lane = drivers[bit]
            if c["type"] != "$buf":
                break
            require(bit not in seen, "Alias loop")
            seen.add(bit)
            bit = c["connections"]["A"][lane]
        return bit

    def roots(name):
        return list(map(root, bits(name)))

    require(roots(LC + "rst_ni") == roots("u_otp_ctrl.rst_ni"), "Unexpected LC reset")
    require(roots(LC + "transition_cmd") == roots(FSM + "trans_cmd_i"), "Unexpected transition command")
    require(roots(LC + "lc_flash_rma_req_o") == roots(FLASH + "rma_req_i"), "Unexpected RMA request")
    inputs, outputs = {}, {"command": bits(LC + "transition_cmd")}
    for tag, bank in (("sw", "u_reg."), ("tap", "u_reg_tap.")):
        for field in ("we", "addr", "wdata", "error"):
            inputs[tag + "_" + field] = bits(LC + bank + "reg_" + field)
    for tag, signal, width, base in (
        ("token", LC + "transition_token_q", 128, 0),
        ("fsm", FSM + "fsm_state_raw_q", 16, 0b1100000001111011),
        ("request", LC + "lc_flash_rma_req_o", 4, 5),
        ("first", SYNC + "u_sync_1.q_o", 4, 5),
        ("second", SYNC + "u_sync_2.q_o", 4, 5),
        ("state", FLASH + "state_q", 4, 0),
        ("ack", FLASH + "rma_ack_q", 4, 5),
    ):
        owner = LC if signal.startswith(LC) else "u_flash_ctrl."
        q = roots(signal)
        require(len(q) == width, "Unexpected width at " + signal)
        d = []
        for offset, bit in enumerate(q):
            _, cell, lane = drivers[bit]
            p, param = cell["connections"], cell["parameters"]
            require(cell["type"] == "$aldff" and p["Q"][lane] == bit
                    and list(map(root, p["CLK"])) == roots(owner + "clk_i")
                    and list(map(root, p["ALOAD"])) == roots(owner + "rst_ni")
                    and int(param["CLK_POLARITY"], 2) == 1 and int(param["ALOAD_POLARITY"], 2) == 0
                    and int(p["AD"][lane]) == (base >> offset & 1), "Unexpected register at " + signal)
            d.append(p["D"][lane])
        inputs[tag], outputs[tag + "_d"] = q, d
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Overlapping inputs")
    cells, extra = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    inputs["free"] = sorted(extra)
    return module(cells, inputs, outputs)


def prove(out, dut):
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["free"]["bits"])
    quiet = "sat -set-def-inputs -set sw_we 0 -set tap_we 0"
    show = "-show sw_we -show tap_we -show sw_addr -show tap_addr -show command -show changed -dump_json"
    commands = [
        "read_json dut.json", f"read_verilog -sv -D FREE={width} miter.sv",
        "hierarchy -check -top miter", "proc", "flatten", "check -assert", "setundef -anyseq", "opt -full",
        f"{quiet} -verify -prove changed 0 -prove command 0",
        f"{quiet} -set lc_safe 1 -set request 5 -verify -prove lc_safe_d 1 -prove request_d 5",
        (f"{quiet} -set request 5 -set first 5 -set second 5 -set flash_safe 1 "
         "-verify -prove first_d 5 -prove second_d 5 -prove flash_safe_d 1 -prove ack_d 5"),
        f"{quiet} -set lc_mask 1 -set request 5 -verify -prove lc_mask_d 1 -prove request_d 5",
        f"{quiet} -set projected 1 -verify -prove projected_d 1 -prove ack_d 5",
        (f"{quiet} -set request 5 -set first 5 -set second 5 -set state 7 -set ack_d 10 "
         "-set valid_change 1 -show request -show state -show ack -show ack_d -dump_json prior.json"),
        # Omit LC reset, then omit Flash reset. Each breaks a different stage.
        (f"{quiet} -set request 10 -set first 5 -set second 5 -set state 0 -set ack 5 -set first_d 10 "
         "-show request -show first -show first_d -dump_json prior_request.json"),
        (f"{quiet} -set fsm 16'hc07b -set request 5 -set first 5 -set second 10 -set state 4 -set state_d 5 "
         "-show request -show second -show state -show state_d -dump_json prior_stage.json"),
        # CntIncrSt can leave bit 15 clear. FlashRmaSt can raise a request.
        (f"{quiet} -set fsm 16'hcec9 -set request 5 -set fsm_d[15] 0 "
         "-show fsm -show fsm_d -dump_json msb_only.json"),
        (f"{quiet} -set fsm 16'h6eb0 -set request 5 -set request_d 10 "
         "-show fsm -show request -show request_d -dump_json low_only.json"),
    ]
    for tag, other in (("sw", "tap"), ("tap", "sw")):
        pins = f"sat -set-def-inputs -set {other}_we 0"
        for lane in range(4):
            commands.append(f"{pins} -set changed {1 << lane} {show} {tag}_{lane}.json")
        commands.append(f"{pins} -set command 1 {show} {tag}_command.json")
        commands.append(
            f"{pins} -set fsm 16'hf6bc -set command 1 -set projected 1 -set projected_d 0 "
            f"-show sw_we -show tap_we -show fsm -show command -show projected -show projected_d "
            f"-dump_json {tag}_dispatch.json")
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 5
            and log.count("SAT solving finished - model found:") == 17, "Missing proof or witness")


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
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
        dut = extract(json.loads(net.read_bytes())["modules"][TOP])
    prove(out, dut)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Yosys JSON from the same checkout")
    args = cli.parse_args()
    run(args.output, args.net)
