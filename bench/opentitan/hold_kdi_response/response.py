"""Find the earliest KDI write enables after a grant in the Earlgrey control cone."""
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
from bench.opentitan.hold_kdi_idle import kdi
from bench.opentitan.hold_kdi_idle.kdi import ROOT, require


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][ROOT + name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit):
            _, cell, lane = drivers[bit]
            if cell["type"] != "$buf":
                break
            require(bit not in seen, "Alias loop")
            seen.add(bit)
            bit = cell["connections"]["A"][lane]
        return bit

    def roots(word):
        return list(map(root, word))

    for pin, net in (("flash_otp_key_i", "flash_ctrl_otp_req"), ("sram_otp_key_i", "otp_ctrl_sram_otp_key_req"),
                     ("rst_ni", "u_otp_ctrl.rst_ni"), ("clk_i", "u_otp_ctrl.clk_i")):
        require(roots(bits(pin)) == roots(top["netnames"][net]["bits"]), "Unexpected KDI pin " + pin)
    require(roots(bits("otbn_otp_key_i")) == ["0"], "Unexpected OTBN request")
    grants = roots(bits("gnt"))
    require(roots(bits("flash_otp_key_o")[-2:]) == [grants[1], grants[0]], "Unexpected Flash ACK mapping")
    sram = bits("sram_otp_key_o")
    require(roots([sram[len(sram) // 2 - 1], sram[-1]]) == grants[3:5], "Unexpected SRAM ACK mapping")
    ports = {"flash": "flash_otp_key_i", "sram": "sram_otp_key_i", "escalate": "escalate_en_i",
             "enable": "kdi_en_i", "valid": "scrmbl_valid_i", "ack": "edn_ack_i", "ready": "scrmbl_ready_i",
             "mtx_grant": "scrmbl_mtx_gnt_i"}
    inputs = {tag: bits(pin) for tag, pin in ports.items()}
    outputs = {n: bits(n) for n in ("gnt", "key_reg_en", "nonce_reg_en", "seed_valid_reg_en")}
    for tag, name, width in (("state", "state_raw_q", 10), ("seed_cnt", "seed_cnt_q", 2),
                             ("entropy_cnt", "entropy_cnt_q", 2), ("mask", "u_req_arb.gen_normal_case.prio_mask_q", 5)):
        word = roots(bits(name))
        require(len(word) == width, "Unexpected width at " + name)
        d = []
        for bit in word:
            _, cell, lane = drivers[bit]
            p, param = cell["connections"], cell["parameters"]
            require(cell["type"] == "$aldff" and p["Q"][lane] == bit and roots(p["CLK"]) == roots(bits("clk_i"))
                    and roots(p["ALOAD"]) == roots(bits("rst_ni")) and int(param["CLK_POLARITY"], 2) == 1
                    and int(param["ALOAD_POLARITY"], 2) == 0, "Unexpected KDI storage at " + name)
            d.append(p["D"][lane])
        inputs[tag], outputs[tag + "_d"] = word, d

    # The arbiter multiplexes a packed bundle. Keep only control lanes
    # 263:257 so its unrelated operand bus never enters the test model.
    for name, cell in top["cells"].items():
        p = cell["connections"]
        if cell["type"] != "$mux" or len(p["Y"]) != 264 or "u_otp_ctrl" not in name:
            continue
        require("prim_arbiter_tree.sv:" in cell["attributes"]["src"], "Unexpected KDI arbiter")
        narrow = {k: v if k == "S" else v[257:] for k, v in p.items()}
        reduced = dict(cell, connections=narrow, parameters={**cell["parameters"], "WIDTH": f"{7:032b}"})
        for lane, bit in enumerate(narrow["Y"]):
            drivers[bit] = name, reduced, lane

    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) and all(isinstance(b, int) for b in cut), "Overlapping inputs")
    cells, extra = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    require(not extra, "Unexpected state in KDI control cone")
    return module(cells, inputs, outputs)


def prove(out, dut):
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    commands = [
        "read_json dut.json", "read_verilog -sv miter.sv",
        "prep -top miter -flatten", "setundef -anyseq", "opt -full", "check -assert",
    ]
    # Every requester on the pinned design must have a satisfiable grant.
    clients = (1, 2, 8, 16)
    for client in clients:
        commands.append(f"sat -seq 1 -set-init-def -set-def-inputs -set gnt {client} -show gnt")
    rows = []
    # Yosys step 1 is the grant edge itself. Constrain the request
    # sequence only on the existence test, never on the universal proof.
    for group, edge in (("nonce", 5), ("key", 6), ("seed_valid", 11)):
        signal = group + "_reg_en"
        sender = group + ("_q" if group == "seed_valid" else "_out_q")
        path = group + ".json"
        (out / path).unlink(missing_ok=True)
        sat = "sat -set-init-def -set-def-inputs -set-at 1 granted 1"
        commands.append(f"{sat} -seq {edge} -prove {signal} 0 -verify")
        if group == "nonce":
            pins = "-set flash 0 -set sram 1 -set-at 1 flash 2 -set-at 1 sram 0"
        else:
            pins = "-set flash 1 -set sram 0 -set-at 1 flash 0 -set-at 1 sram 1"
        commands.append(f"{sat} -seq {edge+1} -set-at {edge+1} {signal} 1 -set escalate 5 {pins} "
                        "-show flash,sram,escalate,enable,valid,ack,ready,mtx_grant,state,seed_cnt,entropy_cnt,mask "
                        f"-show-outputs -dump_json {path}")
        rows.append([TOP + "." + ROOT + sender, signal, edge - 1, edge, path])
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == len(rows)
            and log.count("SAT solving finished - model found:") == len(rows) + len(clients), "Missing proof or witness")
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("sender", "write_enable", "last_clear_edge", "first_possible_edge", "witness"))
        writer.writerows(rows)


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (kdi.HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        path, = [Path(file) for file in files if file.endswith("/" + suffix)]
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
