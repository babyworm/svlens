"""Prove sysrst FIFO reset retention and exercise a write on the pinned RTL."""

import argparse
import csv
import hashlib
import json
import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, candidate, index, yosys

PREFIX = "top_earlgrey.u_sysrst_ctrl_aon."
FIFO = "u_autoblock.i_cfg_auto_block_timer."
SOURCE = "sync_rptr.u_sync_2.q_o"
WRITE = ("fifo_wptr_q", "fifo_wptr_gray_q", "fifo_rptr_sync_q", "sync_rptr.u_sync_1.q_o", SOURCE)
READ = ("fifo_rptr_q", "fifo_rptr_gray_q", "sync_wptr.u_sync_1.q_o", "sync_wptr.u_sync_2.q_o")


def require(condition, why):
    if not condition:
        raise ValueError(why)


def prepare(out):
    files = FILELIST.read_text()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        src = HERE.parent / name
        require(
            str(src) in files.splitlines() and hashlib.sha256(src.read_bytes()).hexdigest() == digest,
            f"Missing or changed pinned RTL: {name}",
        )

    fifo = HERE.parent / ".ot-src/hw/ip/prim/rtl/prim_fifo_async.sv"
    rtl = fifo.read_text()
    old = "assign fifo_wptr_sync_combi = {fifo_wptr_gray_sync[PTR_WIDTH-1], ^fifo_rptr_gray_sync};"
    require(rtl.count(old) == 1, "Unexpected Gray decoder")
    new = old.replace("^fifo_rptr_gray_sync", "^fifo_wptr_gray_sync")
    (out / "mutant.sv").write_text(rtl.replace(old, new))
    (out / "write.sv").write_bytes((HERE / "write.sv").read_bytes())
    for tag, contents in (("original", files), ("mutant", files.replace(str(fifo), "mutant.sv"))):
        (out / f"{tag}.f").write_text(
            contents.replace(str(HERE.parent), os.path.relpath(HERE.parent, out))
        )


def discover(top):
    drivers = index(top)
    nets = {k: v["bits"] for k, v in top["netnames"].items()}

    def stem(bit):
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    def ff(name, write, low=0):
        bits = nets[name]
        _, cell, lane = drivers[bits[low]]
        pins, params = cell["connections"], cell["parameters"]
        clk, reset = ("clk_i", "rst_ni") if write else ("clk_aon_i", "rst_aon_ni")
        require(
            cell["type"] == "$aldff"
            and lane == 0
            and pins["Q"] == bits[low : low + len(pins["Q"])]
            and int(params["CLK_POLARITY"], 2) == 1
            and int(params["ALOAD_POLARITY"], 2) == 0
            and [stem(b) for b in pins["CLK"]] == nets[clk]
            and [stem(b) for b in pins["ALOAD"]] == nets[reset],
            f"Unexpected FF {name}",
        )
        return pins

    fifos = sorted(n.removesuffix(SOURCE) for n in nets if n.endswith(SOURCE))
    strobes = {b[0]: k for k, b in nets.items() if k.startswith("u_reg.") and k.endswith(".qe")}
    timers = []
    for name in sorted(n for n in nets if ".cfg_" in n and n.endswith("_timer") and "$" not in n):
        for low, bit in enumerate(nets[name]):
            if drivers.get(bit) and drivers[bit][1]["type"] == "$aldff" and drivers[bit][2] == 0:
                timers.append((name, low, ff(name, False, low)))

    rows, state = [], set()
    for path in fifos:
        strobe = strobes[stem(nets[path + "wvalid_i"][0])]
        ff(strobe, True)
        state.add(strobe)
        for reg in WRITE + READ:
            pins = ff(path + reg, reg in WRITE)
            require(len(pins["Q"]) == 2, f"Unexpected pointer width in {path}")
            state.add(path + reg)
        source = path + SOURCE

        def reached(pins, bits=nets[source]):
            return all(candidate(drivers, pins["D"], b) for b in bits)

        # Locate the actual timer FF in the packed vector, independent of report ordering.
        ((timer, offset, pins),) = [entry for entry in timers if reached(entry[2])]
        state.add(timer)
        local = path.rsplit(".", 2)[0] + "." + timer.split(".")[-1]
        for dest, low, bank in [(local, offset, pins)] + [
            (path + reg, 0, ff(path + reg, False)) for reg in READ[:2]
        ]:
            require(reached(bank), f"No combinational path to {dest}")
            rows.append(
                {
                    "source": PREFIX + source,
                    "dest": PREFIX + dest,
                    "strobe": PREFIX + strobe,
                    "lsb": low,
                    "width": len(bank["Q"]),
                    "reset_no_write": "held",
                }
            )
    require(len(fifos) == 11 and sum(len(nets[k]) for k in state) == 445, "Incomplete inventory")
    return sorted(state), rows


def prove(out, state):
    zero = " ".join(f"-prove {name} 0" for name in state)
    prior = " ".join(f"-set-at 1 {name} 0" for name in state)
    yosys(
        out,
        "proof",
        f"""read_json net.json
memory_map
async2sync
opt_clean
check -assert
sat -seq 1 -set rst_ni 0 -set rst_aon_ni 0 {zero} -verify
sat -seq 2 -set rst_ni 1 -set rst_aon_ni 1 -set-at 1 u_reg.reg_we 0 {prior} -prove-skip 1 {zero} -verify
sat -seq 1 -set rst_ni 1 -set rst_aon_ni 0 -set u_reg.reg_we 0 -prove {FIFO}{SOURCE} 0 -falsify
sat -seq 1 -set rst_ni 0 -set rst_aon_ni 1 -set u_reg.reg_we 0 -prove {FIFO}fifo_rptr_q 0 -falsify
""",
    )


def control(out, tag):
    design = "mutant" if tag == "mutant" else "original"
    req = "-set rst_n 1 -set-at 1 rst_n 0 -set write 0 -set-at 2 write 1"
    if tag == "two":
        req += " -set-at 4 write 1"
    prefix = "dut." + FIFO
    timer = "dut.u_autoblock.cfg_auto_block_timer"
    signals = (
        "wvalid_i",
        "wready_o",
        "fifo_wptr_gray_sync",
        "fifo_wptr_sync_combi",
        "fifo_rptr_gray_sync",
        "empty_rclk",
        "fifo_rptr_q",
        "rvalid_o",
        "rdata_o",
    )
    show = " ".join("-show " + prefix + name for name in signals)
    end = 12 if tag == "two" else 8
    target = prefix + "fifo_rptr_gray_sync" if tag == "two" else timer
    expected = {"original": 0, "mutant": 4660, "two": 3}[tag]
    (out / f"{tag}.vcd").unlink(missing_ok=True)
    yosys(
        out,
        tag,
        f"""read_slang --top write_control --single-unit --ignore-assertions -F {design}.f write.sv
flatten
memory_map
async2sync
setattr -set keep 1 w:{prefix}* w:{timer} w:dut.u_reg.reg_*
opt -full
check -assert
sat -seq {end} {req} -prove-skip {end - 1} -prove {target} {expected} -verify
sat -seq {end} {req} -show rst_n -show write -show accepted -show ack -show dut.u_reg.reg_we -show dut.u_reg.reg_error -show {timer} {show} -dump_vcd {tag}.vcd
""",
    )
    log = (out / f"{tag}.log").read_text()
    trace = {
        (int(t), n): int(v)
        for t, n, v in re.findall(r"^\s*(\d+)\s+\\(\S+)\s+(\d+)\s", log, re.MULTILINE)
    }
    require(trace[end, target] == expected, f"Missing {tag} witness")
    for step in [2, 4] if tag == "two" else [2]:
        require(
            trace[step, "accepted"] == trace[step + 1, "ack"] == 1
            and trace[step, "dut.u_reg.reg_error"] == 0
            and trace[step + 1, prefix + "wvalid_i"] == trace[step + 1, prefix + "wready_o"] == 1,
            f"Unaccepted write in {tag}",
        )
    if tag == "two":
        require(
            [trace[i, prefix + "fifo_rptr_gray_sync"] for i in (10, 11, 12)] == [0, 1, 3]
            and all(trace[i, "dut.u_reg.reg_we"] == 0 for i in range(5, 13)),
            "Missing delayed read-pointer change after two writes",
        )
    else:
        valid = int(tag == "mutant")
        require(
            trace[6, prefix + "fifo_wptr_gray_sync"] == 1
            and trace[6, prefix + "rdata_o"] == 4660
            and trace[6, prefix + "fifo_wptr_sync_combi"] == trace[6, prefix + "rvalid_o"] == valid
            and trace[6, prefix + "empty_rclk"] == 1 - valid
            and trace[7, timer] == expected,
            f"Unexpected read in {tag}",
        )


def generate(out):
    out.mkdir(parents=True, exist_ok=True)
    report = out / "observed.csv"
    report.unlink(missing_ok=True)
    prepare(out)
    yosys(
        out,
        "extract",
        """read_slang --top sysrst_ctrl --single-unit --ignore-assertions -F original.f
flatten
write_json -noscopeinfo net.json
""",
    )
    state, rows = discover(json.loads((out / "net.json").read_bytes())["modules"]["sysrst_ctrl"])
    prove(out, state)
    for name in ("original", "mutant", "two"):
        control(out, name)
    with report.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    generate(parser.parse_args().out)
