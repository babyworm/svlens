"""Check whether live host requests can change word_cnt at a single edge."""

import argparse
import csv
import json
import shutil
from pathlib import Path

from flash import FILELIST, HERE, TOP, bind, candidate, cone, elaborate, module, yosys

LCMGR = "u_flash_ctrl.u_flash_hw_if."
CONTROLS = ("advance", "clear", "bypass")


def share_undef(cells, shared, next_bit):
    """Turn RTL don't-care inputs into shared free bits across both miter copies."""
    updated = {}
    extra = list(shared)
    for name, cell in cells.items():
        pins = cell["connections"]
        copied = None
        for port, direction in cell["port_directions"].items():
            if direction != "input":
                continue
            values = pins[port]
            if "x" not in values:
                continue
            if copied is None:
                copied = {k: list(v) for k, v in pins.items()}
            for i, bit in enumerate(copied[port]):
                if bit == "x":
                    extra.append(next_bit)
                    copied[port][i] = next_bit
                    next_bit += 1
        updated[name] = cell if copied is None else dict(cell, connections=copied)
    return updated, extra


def extract(top):
    drivers, nets, ports, flop, stem, source, src = bind(top)
    (timer,) = src["Q"]
    dest = LCMGR + "word_cnt"
    target = flop(dest, 10, "flash_ctrl_lcmgr.sv:484.")
    state = flop(LCMGR + "rma_state_q", 3, "flash_ctrl_lcmgr.sv:464.")
    beat = flop(LCMGR + "beat_cnt", 1, "flash_ctrl_lcmgr.sv:502.")
    for ctrl in (state, beat):
        for key in ("CLK", "ALOAD"):
            if stem(target[key]) != stem(ctrl[key]):
                raise ValueError("Different clock or asynchronous load")
    for key in ("CLK", "ALOAD"):
        cone(drivers, ports, target[key], timer)
    if stem(src["CLK"]) == stem(target["CLK"]):
        raise ValueError("Shared clock net")
    host = []
    response = []
    for bank in (0, 1):
        core = f"u_flash_eflash.gen_flash_cores[{bank}].u_core."
        (req,) = nets[core + "host_req_i"]
        (rsp,) = nets[core + "ctrl_rsp_vld"]
        if not candidate(drivers, [req], timer):
            raise ValueError(f"Missing timer candidate at bank {bank} host_req_i")
        host.append(req)
        response.append(rsp)
    pins = {
        "host": host,
        "prev": target["Q"],
        "state": state["Q"],
        "beat": beat["Q"],
    }
    cut = {b for bits in pins.values() for b in bits}
    if len(cut) != 16 or timer in cut:
        raise ValueError("Unexpected boundary")
    outputs = {
        "next": target["D"],
        "done": nets[LCMGR + "done_i"],
        "clr": nets[LCMGR + "word_cnt_clr"],
        "inc": nets[LCMGR + "word_cnt_incr"],
        "response": response,
    }
    cells, regs = cone(
        drivers, cut, [bit for word in outputs.values() for bit in word], timer
    )
    next_bit = max(drivers) + 1
    cells, pins["shared"] = share_undef(cells, sorted(regs), next_bit)
    return source, TOP + "." + dest, module(cells, pins, outputs)


def prove(out, filelist=FILELIST):
    out.mkdir(parents=True, exist_ok=True)
    labels = out / "labels.csv"
    labels.unlink(missing_ok=True)
    elaborate(out, filelist)
    top = json.loads((out / "net.json").read_bytes())["modules"][TOP]
    src, dst, dut = extract(top)
    del top
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))
    shutil.copy(HERE / "word_count_miter.sv", out / "miter.sv")
    width = len(dut["ports"]["shared"]["bits"])
    witnesses = []
    probes = []
    for control in CONTROLS:
        witness = out / f"{control}.json"
        witness.unlink(missing_ok=True)
        witnesses.append(witness)
        probes.append(
            f"sat -set-def-inputs -falsify -prove {control} 0 -dump_json {witness.name}"
        )
    trials = "\n".join(probes)
    yosys(
        out,
        "word_count",
        f"""read_json dut.json
read_verilog -sv -D WIDTH={width} miter.sv
hierarchy -top miter
flatten
opt -full
check -assert
sat -set-def-inputs -verify -prove diff 0
{trials}
""",
    )
    log = (out / "word_count.log").read_text()
    if (
        log.count("SAT proof finished - no model found: SUCCESS!") != 1
        or log.count("SAT proof finished - model found: FAIL!") != len(CONTROLS)
        or not all(
            any(
                v["name"] == control and v["wave"].startswith("1")
                for v in json.loads(witness.read_text())["signal"]
            )
            for control, witness in zip(CONTROLS, witnesses, strict=True)
        )
    ):
        raise ValueError("Incomplete SAT results")
    with labels.open("w", newline="") as f:
        csv.writer(f, lineterminator="\n").writerows(
            [
                ["source", "dest", "width", "edge_diff", *CONTROLS],
                [
                    src,
                    dst,
                    len(dut["ports"]["prev"]["bits"]),
                    "unsat",
                    *(["sat"] * len(CONTROLS)),
                ],
            ]
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    prove(args.out)
