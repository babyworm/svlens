"""Check flash_ctrl read/erase/prog-error/lcmgr one-edge guards on flattened Earlgrey RTL."""

import argparse
import csv
import json
import shutil
from collections import Counter
from pathlib import Path

from flash import FILELIST, HERE, TOP, bind, candidate, cone, elaborate, module, yosys
from word_count import share_undef

CTRL = "u_flash_ctrl."
GATE_BLOCKED = (
    "adapter_rvalid",
    "u_flash_ctrl_prog.st",
    "u_flash_ctrl_rd.cnt",
    "u_flash_ctrl_rd.st",
    "u_rd_fifo.gen_normal_fifo.fifo_rptr",
    "u_rd_fifo.gen_normal_fifo.fifo_wptr",
    "u_reg_core.u_erase_suspend.q",
    "u_reg_core.u_op_status_err.q",
    "u_reg_core.u_socket.dev_select_outstanding",
    "u_reg_core.u_socket.num_req_outstanding",
    "u_reg_core.u_status_rd_empty.q",
    "u_to_rd_fifo.u_reqfifo.gen_normal_fifo.fifo_wptr",
    "u_to_rd_fifo.u_sramreqfifo.gen_normal_fifo.fifo_wptr",
)
LCMGR_BLOCKED = (
    "u_flash_hw_if.addr_cnt_q",
    "u_flash_hw_if.seed_cnt_q",
    "u_flash_hw_if.validate_q",
    "u_flash_hw_if.err_sts",
)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def reaches_around(drivers, roots, stops, targets):
    todo, seen = [b for b in roots if isinstance(b, int)], set()
    while todo:
        bit = todo.pop()
        if bit in seen or bit in stops:
            continue
        seen.add(bit)
        if bit in targets:
            return True
        drv = drivers.get(bit)
        if not drv:
            continue
        _, cell, lane = drv
        kind, pins = cell["type"], cell["connections"]
        if kind in {"$aldff", "$dff", "$dffe", "$adff"} or kind.startswith("$mem"):
            continue
        if kind == "$buf":
            todo.append(pins["A"][lane])
        else:
            for port, direction in cell["port_directions"].items():
                if direction == "input":
                    todo.extend(pins[port])
    return False


def extract(top):
    drivers, nets, ports, flop, stem, source, src = bind(top)
    (timer,) = src["Q"]
    base = flop(CTRL + "u_flash_ctrl_prog.st", 1, "flash_ctrl_prog.sv:")
    f_clk = stem(base["CLK"])
    f_aload = stem(base["ALOAD"])
    require(stem(src["CLK"]) != f_clk, "Shared clock net between timer and flash_ctrl")

    host = []
    ctrl_rsp = []
    for bank in (0, 1):
        core = f"u_flash_eflash.gen_flash_cores[{bank}].u_core."
        (req,) = nets[core + "host_req_i"]
        (rsp,) = nets[core + "ctrl_rsp_vld"]
        require(candidate(drivers, [req], timer), f"Missing timer at bank {bank} host_req_i")
        host.append(req)
        ctrl_rsp.append(rsp)

    rd_done = nets[CTRL + "u_flash_mp.rd_done_i"]
    erase_done = nets[CTRL + "u_flash_mp.erase_done_i"]
    prog_done = nets[CTRL + "u_flash_mp.prog_done_i"]
    prog_st = nets[CTRL + "u_flash_ctrl_prog.st_nxt"]
    prog_err = nets[CTRL + "u_flash_ctrl_prog.op_err_o"]
    for name, bits in (
        ("rd_done_i", rd_done),
        ("erase_done_i", erase_done),
        ("prog_done_i", prog_done),
        ("prog_st_nxt", prog_st),
        ("prog_err_o", prog_err),
    ):
        require(len(bits) == 1, f"Unexpected width for {name}")
        require(
            any(candidate(drivers, bits, h) for h in host),
            f"Missing host_req_i candidate at {name}",
        )

    stop_bits = set()
    for bits in (rd_done, erase_done, prog_st, prog_err):
        for bit in bits:
            stop_bits.add(bit)
            stop_bits.add(stem([bit]))

    host_and_timer = set(host) | {timer}
    rows = []
    lcmgr_d = {}
    for short in GATE_BLOCKED + LCMGR_BLOCKED:
        full = CTRL + short
        cell = top["cells"]["$driver$" + full]
        p = cell["connections"]
        require(
            cell["type"] == "$aldff"
            and stem(p["CLK"]) == f_clk
            and "ALOAD" in p
            and stem(p["ALOAD"]) == f_aload,
            f"Mismatched clock/reset at {full}",
        )
        for key in ("CLK", "ALOAD"):
            cone(drivers, ports, p[key], timer)
        require(
            any(candidate(drivers, p["D"], h) for h in host),
            f"Missing host_req_i candidate at {full}",
        )
        if short in GATE_BLOCKED:
            require(
                not reaches_around(drivers, p["D"], stop_bits, host_and_timer),
                f"Bypass around 4 blocked gates at {full}",
            )
            via = "rd_erase_prog_gates"
        else:
            lcmgr_d[short] = p["D"]
            via = "lcmgr_direct"
        rows.append(
            {
                "source": source,
                "dest": f"{TOP}.{full}",
                "width": len(p["Q"]),
                "proof": "blocked",
                "mechanism": via,
            }
        )

    outputs = {
        "rd_done": rd_done,
        "erase_done": erase_done,
        "prog_st_d": prog_st,
        "prog_err": prog_err,
        "addr_cnt_d": lcmgr_d["u_flash_hw_if.addr_cnt_q"],
        "seed_cnt_d": lcmgr_d["u_flash_hw_if.seed_cnt_q"],
        "validate_d": lcmgr_d["u_flash_hw_if.validate_q"],
        "err_sts_d": lcmgr_d["u_flash_hw_if.err_sts"],
        "prog_done": prog_done,
        "ctrl_rsp": ctrl_rsp,
    }
    cells, regs = cone(
        drivers,
        set(host),
        [bit for word in outputs.values() for bit in word],
        timer,
    )
    next_bit = max(drivers) + 1
    cells, shared = share_undef(cells, sorted(regs), next_bit)
    dut = module(cells, {"shared": shared, "host": host}, outputs)
    return rows, dut


def prove(out, filelist=FILELIST):
    out.mkdir(parents=True, exist_ok=True)
    labels = out / "labels.csv"
    labels.unlink(missing_ok=True)
    if not (out / "net.json").is_file():
        elaborate(out, filelist)
    top = json.loads((out / "net.json").read_bytes())["modules"][TOP]
    rows, dut = extract(top)
    del top
    (out / "ctrl_dut.json").write_text(json.dumps({"modules": {"ctrl_dut": dut}}))
    shutil.copy(HERE / "ctrl_miter.sv", out / "ctrl_miter.sv")
    width = len(dut["ports"]["shared"]["bits"])
    yosys(
        out,
        "ctrl_guard",
        f"""read_json ctrl_dut.json
read_verilog -sv -D SHARED_W={width} ctrl_miter.sv
hierarchy -top ctrl_miter
flatten
opt -full
check -assert
sat -set-def-inputs -verify -prove diff_any_blocked 0
sat -set-def-inputs -falsify -prove diff_prog_done 0 -dump_json open_prog_done.json
sat -set-def-inputs -falsify -prove diff_ctrl_rsp 0 -dump_json open_ctrl_rsp.json
""",
    )
    log = (out / "ctrl_guard.log").read_text()
    require(
        log.count("SAT proof finished - no model found: SUCCESS!") == 1
        and log.count("SAT proof finished - model found: FAIL!") == 2,
        "Incomplete flash_ctrl SAT results",
    )
    for wname, sig in (
        ("open_prog_done.json", "diff_prog_done"),
        ("open_ctrl_rsp.json", "diff_ctrl_rsp"),
    ):
        require(
            any(
                v["name"] == sig and v["wave"].startswith("1")
                for v in json.loads((out / wname).read_bytes())["signal"]
            ),
            f"Missing witness assertion for {sig} in {wname}",
        )
    with labels.open("w", newline="") as f:
        writer = csv.DictWriter(
            f,
            fieldnames=["source", "dest", "width", "proof", "mechanism"],
            lineterminator="\n",
        )
        writer.writeheader()
        writer.writerows(rows)
    return rows


def compare(rows, report_path):
    crossings = json.loads(report_path.read_bytes())["crossings"]
    by_pair = {}
    for row in crossings:
        by_pair.setdefault((row["source"], row["dest"]), []).append(row)
    counts = Counter()
    for row in rows:
        matches = by_pair.get((row["source"], row["dest"]), [])
        if len(matches) != 1:
            outcome = "miss" if not matches else "ambiguous"
        else:
            hc = matches[0].get("hold_check") or {}
            outcome = (
                "excluded"
                if hc.get("status") == "proven"
                and "at this edge" in hc.get("reason", "")
                else "reported"
            )
        counts[(row["mechanism"], outcome)] += 1
    return counts


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    rows = prove(args.out)
    if args.report:
        for key, value in sorted(compare(rows, args.report).items()):
            print(f"{key[0]:22s} {key[1]:10s} {value}")
