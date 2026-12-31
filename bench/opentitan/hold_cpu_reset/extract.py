"""Extract only the power, reset, clock status, slot and PC controls."""

import hashlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
HW = ROOT / ".ot-src/hw"
IP = HW / "ip"
TOP = HW / "top_earlgrey/ip"
PRIM = IP / "prim/rtl"
GEN = ROOT / "filelists/generated/top_earlgrey"
HEADER = "// Copyright lowRISC contributors.\n// SPDX-License-Identifier: Apache-2.0\n"


def lines(path, start, end):
    return "\n".join(path.read_text().splitlines()[start-1:end]) + "\n"


def prepare(out):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        if hashlib.sha256((ROOT / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected RTL {path}")

    power = IP / "pwrmgr/rtl"
    p = power / "pwrmgr_pkg.sv"
    fsm = power / "pwrmgr_fsm.sv"
    reset = TOP / "rstmgr/rtl/autogen"
    r = reset / "rstmgr.sv"
    regs = reset / "rstmgr_reg_top.sv"
    clk = TOP / "clkmgr/rtl/autogen/clkmgr.sv"
    pkgs = HEADER + "package lc_ctrl_pkg;\n" + lines(IP / "lc_ctrl/rtl/lc_ctrl_pkg.sv", 34, 40)
    pkgs += "endpackage\npackage pwrmgr_reg_pkg;\n" + lines(TOP / "pwrmgr/rtl/autogen/pwrmgr_reg_pkg.sv", 16, 16)
    pkgs += "endpackage\n" + lines(p, 8, 14) + lines(p, 61, 81) + lines(p, 162, 193)
    pkgs += "endpackage\n" + lines(reset / "rstmgr_pkg.sv", 15, 23) + lines(reset / "rstmgr_pkg.sv", 58, 61)
    pkgs += "endpackage\n" + lines(reset / "rstmgr_reg_pkg.sv", 7, 11) + "endpackage\n"
    (out / "types.sv").write_text(pkgs)

    # The slow completion handshake can take any value on each IO/4 edge.
    (out / "power.sv").write_text(lines(fsm, 1, 160) + "  wire lc_done = lc_done_i;\n" + lines(fsm, 185, 408))
    (out / "status.svh").write_text(HEADER + lines(clk, 210, 215) + lines(clk, 328, 382))
    ctrl = lines(r, 116, 129) + lines(r, 141, 142) + lines(r, 156, 178) + lines(r, 665, 695)
    ctrl += lines(r, 713, 714) + lines(r, 744, 745)
    ctrl += lines(regs, 889, 890) + lines(regs, 445, 467).replace("(rst_ni)", "(local_rst_n)")
    # Project the two CSR bank fields and observe only the next-PC slot.
    ctrl += lines(r, 728, 738).replace("$bits(ibex_pkg::crash_dump_t)", "128")
    aliases = {
        "reg2hw.cpu_info_ctrl.en.q": "armed", "reg2hw.cpu_info_ctrl.index.q": "4'd2",
        "hw2reg.cpu_info_ctrl.en.d": "clear_data", "hw2reg.cpu_info_ctrl.en.de": "clear_en",
        "hw2reg.cpu_info_attr.d": "", "hw2reg.cpu_info.d": "stored",
    }
    for key in sorted(aliases, key=len, reverse=True):
        ctrl = ctrl.replace(key, aliases[key])
    (out / "reset.svh").write_text(HEADER + ctrl)
    (out / "pc.svh").write_text(HEADER + lines(HW / "vendor/lowrisc_ibex/rtl/ibex_icache.sv", 962, 975))
    files = [out / "types.sv", GEN / "prim_flop.sv", GEN / "prim_flop_2sync.sv", GEN / "prim_clock_mux2.sv",
             PRIM / "prim_subreg_arb.sv", PRIM / "prim_subreg.sv", PRIM / "prim_lc_sender.sv", out / "power.sv",
             IP / "rstmgr/rtl/rstmgr_ctrl.sv", IP / "rstmgr/rtl/rstmgr_crash_info.sv", HERE / "cpu.sv"]
    return "read_slang --top cpu --single-unit --ignore-assertions -DSYNTHESIS -I" + str(PRIM) + " -I. " + " ".join(map(str, files))
