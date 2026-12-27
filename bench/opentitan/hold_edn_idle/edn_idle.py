"""Inductive control proof for the Earlgrey KDI EDN acknowledge pin."""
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
from bench.opentitan.hold_kdi_idle.kdi import require

PIN = "u_otp_ctrl.u_otp_ctrl_kdi.edn_ack_i"
REG = "u_edn0.u_reg."
EP = "u_edn0.u_edn_core.gen_ep_blk[1].u_edn_ack_sm_ep."
ARB = "u_otp_ctrl.u_edn_arb."
REQ = "u_otp_ctrl.u_prim_edn_req."
SYNC = REQ + "u_prim_sync_reqack_data.u_prim_sync_reqack."
FIFO = REQ + "u_prim_packer_fifo."


def extract(top):
    drivers = index(top)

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

    def bits(name):
        return list(map(root, top["netnames"][name]["bits"]))

    # rstmgr_out_t places nine two-bit fields below rst_sys_n.
    require(bits("u_edn0.rst_ni") == bits("rstmgr_aon_resets")[19:20] == bits(REQ + "rst_edn_ni"),
            "Unexpected EDN reset")
    require(bits(PIN) == bits(ARB + "gnt_o")[:1] and bits(SYNC + "dst_ack_i") == bits(EP + "ack_o"),
            "Unexpected EDN endpoint")
    inputs = {
        "reg_we": bits(REG + "reg_we"), "error": bits(REG + "reg_error"),
        "hit": bits(REG + "addr_hit")[5:6], "enable_wd": bits(REG + "ctrl_edn_enable_wd"),
        "requests": bits(ARB + "req_i"), "mask": bits(ARB + "gen_normal_case.prio_mask_q"),
        "available": bits(EP + "fifo_not_empty_i"), "dst_req": bits(SYNC + "dst_req"), "clear": bits(FIFO + "clr_q"),
    }
    cut = [b for word in inputs.values() for b in word]
    require(len(set(cut)) == len(cut) == 11 and all(isinstance(b, int) for b in cut), "Unexpected control cuts")

    # Discover the register support from a single pin. The expected names
    # only check the discovered cone and assign each bit to its clock.
    roots = bits(PIN)
    state = {}
    while True:
        cells, ff = cone(drivers, set(cut), roots, None)
        new = ff - state.keys()
        if not new:
            break
        for bit in new:
            _, cell, lane = drivers[bit]
            p, param = cell["connections"], cell["parameters"]
            require(cell["type"] == "$aldff" and p["Q"][lane] == bit and int(param["CLK_POLARITY"], 2) == 1
                    and int(param["ALOAD_POLARITY"], 2) == 0, "Unexpected register")
            state[bit] = p["D"][lane], root(p["AD"][lane]), root(p["CLK"][0]), root(p["ALOAD"][0])
            roots.append(p["D"][lane])

    q = []
    for domain, names, width in (
        ("u_edn0.", [REG + "ctrl_edn_enable_qs", EP + "state_raw_q", SYNC + "dst_fsm_cs", SYNC + "dst_ack_q"], 9),
        ("u_otp_ctrl.", [SYNC + "src_fsm_cs", SYNC + "ack_sync.intq", SYNC + "ack_sync.q_o", FIFO + "depth_q"], 5),
    ):
        word = [b for name in names for b in bits(name)]
        clock, reset = bits(domain + "clk_i")[0], bits(domain + "rst_ni")[0]
        require(len(word) == width and all(b in state and state[b][2:] == (clock, reset) for b in word),
                "Unexpected clock or reset for " + domain)
        q.extend(word)
    require(len(set(q)) == len(state) == 14 and all(state[b][1] in ("0", "1") for b in q),
            "Unexpected support or nonconstant reset")
    outputs = {"edn_ack_i": bits(PIN), "d": [state[b][0] for b in q], "ad": [state[b][1] for b in q]}
    return module(cells, dict(inputs, q=q), outputs)


def prove(out, dut):
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    for path in ("no_otp_reset.json", "allow_write.json"):
        (out / path).unlink(missing_ok=True)
    yosys(out, "prove", """read_json dut.json
read_verilog -sv miter.sv
prep -top miter -flatten
setundef -anyseq
opt -full
check -assert
sat -set-def-inputs -set reg_we 0 -set reset_state 1 -show edn_ack_i
sat -set-def-inputs -set reg_we 0 -set reset_state 1 -prove preserved 1 -prove edn_ack_i 0 -verify
sat -set-def-inputs -set reg_we 0 -set edn_reset_state 1 -set edn_ack_i 1 -show reg_we,edn_ack_i,enable_d -dump_json no_otp_reset.json
sat -set-def-inputs -set reg_we 1 -set reset_state 1 -set enable_d 1 -show reg_we,edn_ack_i,enable_d -dump_json allow_write.json
""")
    log = (out / "prove.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == 1
            and log.count("SAT solving finished - model found:") == 3, "Missing proof or control")
    with (out / "results.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(("pin", "assumption", "property", "result"))
        writer.writerow((TOP + "." + PIN, "both_resets_no_writes", "ack_low_and_14_reset_bits_preserved", "proved"))
        writer.writerow((TOP + "." + PIN, "no_otp_reset", "ack_high", "sat"))
        writer.writerow((TOP + "." + PIN, "allow_write", "enable_d_high", "sat"))


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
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
