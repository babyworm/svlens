"""Prove KDI sender stability during an OTP response gap on pinned Earlgrey."""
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

ROOT = "u_otp_ctrl.u_otp_ctrl_kdi."


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][ROOT + name]["bits"]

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

    def roots(word):
        return list(map(root, word))

    for pin, net in (("flash_otp_key_i", "flash_ctrl_otp_req"), ("sram_otp_key_i", "otp_ctrl_sram_otp_key_req"),
                     ("rst_ni", "u_otp_ctrl.rst_ni")):
        require(roots(bits(pin)) == roots(top["netnames"][net]["bits"]), "Unexpected KDI pin " + pin)
    require(roots(bits("otbn_otp_key_i")) == ["0"], "Unexpected OTBN request")
    ports = {"flash": "flash_otp_key_i", "sram": "sram_otp_key_i", "escalate": "escalate_en_i",
             "enable": "kdi_en_i", "valid": "scrmbl_valid_i", "ack": "edn_ack_i", "ready": "scrmbl_ready_i",
             "grant": "scrmbl_mtx_gnt_i", "src_a": "scrmbl_data_i", "src_b": "edn_data_i",
             "src_c": "scrmbl_key_seed_valid_i"}
    inputs = {tag: bits(pin) for tag, pin in ports.items()}
    outputs = {"pending": bits("req_valid"), "we_k": bits("key_reg_en"), "we_n": bits("nonce_reg_en"),
               "we_v": bits("seed_valid_reg_en")}
    # A packed array may split across FF cells. Match every D to its own Q lane.
    for tag, name, width, base in (("state", "state_raw_q", 10, 0b0111100000), ("k", "key_out_q", 128, 0),
                                  ("n", "nonce_out_q", 256, 0), ("v", "seed_valid_q", 1, 0)):
        word = roots(bits(name))
        require(len(word) == width, "Unexpected width at " + name)
        d = []
        for offset, bit in enumerate(word):
            _, cell, lane = drivers[bit]
            p, param = cell["connections"], cell["parameters"]
            require(cell["type"] == "$aldff" and p["Q"][lane] == bit and roots(p["CLK"]) == roots(bits("clk_i"))
                    and roots(p["ALOAD"]) == roots(bits("rst_ni")) and int(param["CLK_POLARITY"], 2) == 1
                    and int(param["ALOAD_POLARITY"], 2) == 0 and int(p["AD"][lane]) == (base >> offset & 1),
                    "Unexpected KDI storage at " + name)
            d.append(p["D"][lane])
        inputs[tag], outputs[tag + "_d"] = word, d
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Overlapping inputs")
    cells, extra = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    inputs["free"] = sorted(extra)
    return module(cells, inputs, outputs)


def prove(out, dut):
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["free"]["bits"])
    show = "-show-outputs -show valid -show ack -dump_json"
    commands = [
        "read_json dut.json", f"read_verilog -sv -D FREE={width} miter.sv",
        "hierarchy -check -top miter", "proc", "flatten", "check -assert", "setundef -anyseq", "opt -full",
        "sat -set-def-inputs -set valid 0 -set ack 0 -verify -prove held 1 -prove we_k 0 -prove we_n 0 -prove we_v 0",
        "sat -set-def-inputs -set flash 0 -set sram 0 -set quiet 1 -verify -prove quiet_d 1 -prove held 1 -prove pending 0",
        "sat -set-def-inputs -set state 10'b0001111101 -verify -prove held 1",
        (f"sat -set-def-inputs -set state 10'b0001111101 -set flash 1 -set sram 0 -set escalate 5 "
         f"-set quiet_d 0 {show} dispatch.json"),
    ]
    for tag, request in (("prior", 0), ("active", 1)):
        pins = f"sat -set-def-inputs -set flash {request} -set sram 0 -set escalate 5"
        commands.extend([
            (f"{pins} -set state 10'b1100000101 -set ack 0 -set changed_k 1 -set changed_v 1 "
             f"{show} {tag}_valid.json"),
            f"{pins} -set state 10'b1010101110 -set valid 0 -set changed_n 1 {show} {tag}_ack.json",
        ])
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 3
            and log.count("SAT solving finished - model found:") == 5, "Missing proof or witness")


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
