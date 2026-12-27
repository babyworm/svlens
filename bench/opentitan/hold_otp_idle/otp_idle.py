"""Prove one-edge HW_CFG source stability on the actual Earlgrey FF inputs."""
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
from bench.opentitan.hold_boot_done.boot import minimum_masks, projected_codes
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

SCOPE = "u_otp_ctrl.gen_partitions[2].gen_buffered.u_part_buf."
DATA = "u_otp_ctrl_ecc_reg.data_q"
STATE = {"IdleSt": "100110101000", "InitWaitSt": "001110110001", "ErrorSt": "000011011001"}
# State, reset level, observed signal, width, proposition, simultaneous SAT observations.
CONTROLS = {
    "write": ("InitWaitSt", 1, DATA, 1920, "write changes data", ["buffer_reg_en", "data_changed"]),
    "lock": ("ErrorSt", 1, "dout_gate_q", 8, "gate changes", ["gate_changed"]),
    "reset": ("IdleSt", 0, DATA, 1920, "reset changes both banks", ["gate_changed", "data_changed"]),
    "leave": ("IdleSt", 1, "state_raw_q", 12, "next state is CnstyReadSt", ["state_changed"]),
}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def extract(top):
    drivers = index(top)
    nets = {k[len(SCOPE):]: v["bits"] for k, v in top["netnames"].items() if k.startswith(SCOPE)}

    def stem(b):
        seen = set()
        while drivers.get(b):
            _, cell, lane = drivers[b]
            if cell["type"] != "$buf":
                break
            require(b not in seen, "Buffer loop")
            seen.add(b)
            b = cell["connections"]["A"][lane]
        return b

    def net(name):
        return [stem(bit) for bit in nets[name]]

    clk, = net("clk_i")
    rst, = net("rst_ni")
    require(isinstance(clk, int) and isinstance(rst, int) and clk != rst, "Invalid clock or reset")
    require(net("state_raw_q") == net("state_q"), "State decoder does not see state_raw_q")
    enable, = net("buffer_reg_en")
    require(net("u_otp_ctrl_ecc_reg.wren_i") == [enable], "Disconnected ECC write enable")
    inputs, outputs = {}, {"buffer_reg_en": [enable]}
    for name, label, width, step, rtl in (
        ("state_raw_q", "state", 12, 12, "prim_flop.sv"),
        ("dout_gate_q", "gate", 8, 8, "otp_ctrl_part_buf.sv"),
        (DATA, "data", 1920, 64, "otp_ctrl_ecc_reg.sv"),
        ("u_otp_ctrl_ecc_reg.ecc_q", "ecc", 240, 8, "otp_ctrl_ecc_reg.sv"),
        ("cnt_q", "counter", 5, 5, "otp_ctrl_part_buf.sv"),
    ):
        q = net(name)
        require(len(q) == width, f"Wrong width for {name}")
        inputs[name if label == "state" else label + "_q"] = q
        d, ad = [], []
        for lo in range(0, width, step):
            _, cell, lane = drivers[q[lo]]
            pins, par = cell["connections"], cell["parameters"]
            require(cell["type"] == "$aldff" and lane == 0 and rtl + ":" in cell["attributes"]["src"]
                    and pins["Q"] == q[lo:lo + step] and len(pins["D"]) == len(pins["AD"]) == step
                    and all(x in ("0", "1") for x in pins["AD"])
                    and int(par["CLK_POLARITY"], 2) == 1 and int(par["ALOAD_POLARITY"], 2) == 0
                    and [stem(b) for b in pins["CLK"]] == [clk]
                    and [stem(b) for b in pins["ALOAD"]] == [rst], f"Unexpected FF at {name}[{lo}]")
            d.extend(pins["D"])
            ad.extend(pins["AD"])
        outputs[label + "_d"] = d
        if label in ("gate", "data"):
            outputs[label + "_reset"] = ad

    # Cut at the partition's input pins before following any upstream memories.
    external = {b for k, bits in nets.items() if "." not in k and k.endswith("_i")
                and k not in {"clk_i", "rst_ni"} for b in bits if isinstance(b, int)}
    q = [b for word in inputs.values() for b in word]
    require(len(set(q)) == len(q) and not external.intersection(q), "Aliased FF inputs")
    roots = [b for word in outputs.values() for b in word]
    cells, other = cone(drivers, external.union(q), roots, None)
    require(not other, "Untracked state in the HW_CFG transition cone")
    inputs["free_bits"] = sorted(external)
    return module(cells, inputs, outputs)


def prove_masks(out, setup):
    sat = "sat -set-def-inputs -set rst_ni 1"
    query = sat + " -set update 1 -show state_raw_q -all -max 32"
    yosys(out, "project", "\n".join([*setup, query]) + "\n")
    changing = projected_codes((out / "project.log").read_text(), "state_raw_q", 12)
    idle = STATE["IdleSt"]
    proofs, rows = [], []
    for mask in minimum_masks(idle, changing):
        pattern = "".join(bit if used == "1" else "-" for bit, used in zip(idle, mask))
        pins = " ".join(f"-set state_raw_q[{i}] {v}" for i, v in enumerate(reversed(pattern)) if v != "-")
        proofs.append(f"{sat} {pins} -prove update 0 -verify")
        rows.append([TOP + "." + SCOPE + "state_raw_q", 1, idle, " ".join(sorted(changing)), pattern])
    yosys(out, "masks", "\n".join([*setup, *proofs]) + "\n")
    with (out / "masks.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["state", "rst_ni", "reference", "changing_codes", "minimum_pattern"])
        writer.writerows(rows)


def prove_window(out, width):
    (out / "window.sv").write_bytes((HERE / "window.sv").read_bytes())
    sat = "sat -set-def-inputs"
    idle = sat + f" -set-init state_raw_q 12'b{STATE['IdleSt']}"
    read = idle + " -set-at 1 state_d 12'b111111101110"
    commands = [
        "read_json dut.json", f"read_verilog -sv -D FREE_BITS={width} miter.sv window.sv",
        "prep -top window -flatten", "setundef -anyseq", "opt -full", "check -assert",
        idle + " -set-init-def -seq 1 -prove past_init 1 -verify",
        sat + " -set-init-def -seq 1 -set past_init 1 -prove next_past_init 1"
              " -prove data_changed 0 -prove buffer_reg_en 0 -verify",
        read + " -set-init-def -seq 2 -prove update 0 -verify",
    ]
    for tag, start, length in (("direct", idle, 2), ("read", read, 3)):
        for ext in ("json", "vcd"):
            (out / f"{tag}.{ext}").unlink(missing_ok=True)
        # Start unlocked. The next states and the eventual lock come from the RTL.
        commands.append(f"{start} -seq {length} -set-init-zero -set-init gate_q 90 -set-at {length} gate_changed 1 "
                        f"-show free_bits,ecc_q,counter_q -show-outputs -dump_json {tag}.json -dump_vcd {tag}.vcd")
    yosys(out, "window", "\n".join(commands) + "\n")
    log = (out / "window.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 3
            and log.count("SAT solving finished - model found:") == 2, "Incomplete temporal results")
    with (out / "windows.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["signal", "initial_state", "first_next_state", "rst_ni", "property", "edges",
                         "witness_initial_gate", "first_change", "witness"])
        for signal, prop in ((DATA, "holds"), ("buffer_reg_en", "zero")):
            writer.writerow([TOP + "." + SCOPE + signal, STATE["IdleSt"], "*", 1, prop, "until reset", "", "", ""])
        for tag, target, count in (("direct", "*", 1), ("read", "111111101110", 2)):
            writer.writerow([TOP + "." + SCOPE + "dout_gate_q", STATE["IdleSt"], target, 1, "holds", count,
                             "01011010", count + 1, f"{tag}.vcd"])


def prove(out, dut):
    (out / "dut.json").write_text(json.dumps({"modules": {"otp_dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    width = len(dut["ports"]["free_bits"]["bits"])
    commands = ["read_json dut.json", f"read_verilog -sv -D FREE_BITS={width} miter.sv",
                "hierarchy -check -top miter", "flatten", "setundef -anyseq", "opt -full", "check -assert"]

    prove_masks(out, commands)

    def sat(state, rst):
        return f"sat -set-def-inputs -set rst_ni {rst} -set state_raw_q 12'b{STATE[state]}"

    rows = []
    for signal, bits, prop, flag in (
        ("dout_gate_q", 8, "next equals current", "gate_changed"),
        (DATA, 1920, "next equals current", "data_changed"),
        ("buffer_reg_en", 1, "equals zero", "buffer_reg_en"),
    ):
        commands.append(sat("IdleSt", 1) + f" -verify -prove {flag} 0")
        rows.append([TOP + "." + SCOPE + signal, bits, STATE["IdleSt"], 1, prop, "proven", ""])
    for tag, (state, rst, signal, bits, prop, flags) in CONTROLS.items():
        (out / f"{tag}.json").unlink(missing_ok=True)
        # A normal consistency check can leave IdleSt even without an error.
        target = " -set state_d 12'b111111101110" if tag == "leave" else ""
        commands.append(sat(state, rst) + "".join(f" -set {flag} 1" for flag in flags)
                        + target + f" -show-inputs -show-outputs -dump_json {tag}.json")
        rows.append([TOP + "." + SCOPE + signal, bits, STATE[state], rst, prop, "witness", f"{tag}.json"])
    yosys(out, "prove", "\n".join(commands) + "\n")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 3
            and log.count("SAT solving finished - model found:") == len(CONTROLS), "Incomplete SAT results")
    for tag, (state, rst, _, _, _, flags) in CONTROLS.items():
        trace = json.loads((out / f"{tag}.json").read_bytes())["signal"]
        obs = {v["name"]: v["data"][0] if "data" in v else v["wave"][0] for v in trace}
        require(obs["state_raw_q"] == STATE[state] and obs["rst_ni"] == str(rst)
                and all(obs[f] == "1" for f in flags), f"Unexpected {tag} witness")
        for name in ("data", "gate"):
            require((obs[name + "_q"] != obs[name + "_next"]) == (obs[name + "_changed"] == "1"),
                    f"Inconsistent {name} witness")
        if tag == "leave":
            require(obs["state_d"] == "111111101110", "Expected CnstyReadSt")
    prove_window(out, width)
    with (out / "otp_idle.csv").open("w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["signal", "width", "state_raw_q", "rst_ni", "property", "result", "witness"])
        w.writerows(rows)


def generate(out):
    out.mkdir(parents=True, exist_ok=True)
    (out / "otp_idle.csv").unlink(missing_ok=True)
    (out / "masks.csv").unlink(missing_ok=True)
    (out / "windows.csv").unlink(missing_ok=True)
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
        dut = extract(json.loads((work / "net.json").read_bytes())["modules"][TOP])
    prove(out, dut)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    dest = cli.parse_args().output
    generate(dest)
    print((dest / "otp_idle.csv").read_text(), end="")
