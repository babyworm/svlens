"""Test whether arbitrary live-data changes reach the program FFs at one edge."""

import argparse
import csv
import hashlib
import json
import re
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
FILELIST = HERE.parent / "filelists/top_earlgrey.f"
TOP = "top_earlgrey"
FF = {"$aldff", "$dff", "$dffe", "$adff"}


def yosys(out, name, commands):
    (out / f"{name}.ys").write_text(commands)
    with (out / f"{name}.log").open("w") as log:
        subprocess.run(
            ["yosys", "-m", "slang", "-Q", "-s", f"{name}.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=150,
        )


def index(module):
    drivers = {}
    for name, cell in module["cells"].items():
        for port, direction in cell["port_directions"].items():
            if direction == "output":
                for lane, bit in enumerate(cell["connections"][port]):
                    if isinstance(bit, int):
                        drivers[bit] = (
                            (name, cell, lane) if bit not in drivers else None
                        )
    return drivers


def candidate(drivers, roots, timer):
    """Require a structural candidate to the live cut before checking any labels."""
    todo, seen = list(roots), set()
    while todo:
        bit = todo.pop()
        if bit == timer:
            return True
        if bit in seen or not drivers.get(bit):
            continue
        seen.add(bit)
        _, cell, lane = drivers[bit]
        kind, pins = cell["type"], cell["connections"]
        if kind in FF or kind.startswith("$mem"):
            continue
        if kind == "$buf":
            todo.append(pins["A"][lane])
        elif kind == "$mux":
            todo.extend((pins["A"][lane], pins["B"][lane], *pins["S"]))
        else:
            for port, direction in cell["port_directions"].items():
                if direction == "input":
                    todo.extend(pins[port])
    return False


def cone(drivers, inputs, roots, timer):
    """Keep every combinational input. Slang packs unrelated ports into one buffer."""
    todo = list(roots)
    seen, cells, registers = set(), {}, set()
    while todo:
        bit = todo.pop()
        if isinstance(bit, str) or bit in seen:
            continue
        if bit == timer:
            raise ValueError("Unexpected timer path outside the live inputs")
        seen.add(bit)
        if bit in inputs:
            continue
        driver = drivers.get(bit)
        if not driver:
            raise ValueError(f"Unknown or ambiguous driver at bit {bit}")
        name, cell, lane = driver
        kind = cell["type"]
        if kind in FF:
            registers.add(bit)
            continue
        pins = cell["connections"]
        if kind == "$buf":
            todo.append(pins["A"][lane])
            cells[name] = cell
            continue
        if name in cells:
            continue
        if kind.startswith("$mem"):
            raise ValueError("Memory in the retained cone")
        cells[name] = cell
        for port, direction in cell["port_directions"].items():
            if direction == "input":
                todo.extend(pins[port])
    for name, cell in cells.items():
        if cell["type"] == "$buf":
            pins = cell["connections"]
            lanes = [
                i for i, y in enumerate(pins["Y"]) if y in seen and y not in inputs
            ]
            cells[name] = dict(
                cell,
                parameters={**cell["parameters"], "WIDTH": f"{len(lanes):032b}"},
                connections={p: [v[i] for i in lanes] for p, v in pins.items()},
            )
    return cells, registers


def module(cells, pins, outputs):
    ports = {
        k: {"direction": direction, "bits": v}
        for direction, names in (("input", pins), ("output", outputs))
        for k, v in names.items()
    }
    return {"ports": ports, "cells": cells, "netnames": {}}


def reduce_fixture(out, early, fifo):
    fixture = "hold_flash_fifo" if fifo else "hold_flash"
    word = "storage" if fifo else "mask_q"
    controls = ("ready", "slot") if fifo else ("blocked",)
    name = "early" if early else "normal"
    yosys(
        out,
        name,
        f"""read_verilog -sv phase.sv
chparam -set EARLY {int(early)} {fixture}
proc
write_json {name}.json
""",
    )
    m = json.loads((out / f"{name}.json").read_bytes())["modules"][fixture]
    drivers = index(m)
    nets = {k: v["bits"] for k, v in m["netnames"].items()}
    pins = {
        n: nets[n]
        for n in (
            "cnt",
            word,
            "intr_o",
            "live_low_i",
            "live_high_i",
            "completed_i",
            "request",
            *controls,
            "advance",
        )
    }
    outputs = {
        n + "_d": drivers[nets[n][0]][1]["connections"]["D"] for n in (word, "cnt")
    }
    cells, regs = cone(
        drivers,
        {b for bits in pins.values() for b in bits},
        [bit for word in outputs.values() for bit in word],
        None,
    )
    if regs:
        raise ValueError("Unexpected state in reduced receiver")
    return module(cells, pins, outputs)


def storage(drivers, bits):
    """The packed FIFO has a separate unreset DFF for each 64-bit word."""
    slots = []
    for low in (0, 64):
        _, cell, _ = drivers[bits[low]]
        pins = cell["connections"]
        if (
            len(bits) != 128
            or cell["type"] != "$dff"
            or set(pins) != {"D", "CLK", "Q"}
            or pins["Q"] != bits[low : low + 64]
            or int(cell["parameters"]["CLK_POLARITY"], 2) != 1
            or "prim_fifo_sync.sv:144." not in cell["attributes"]["src"]
        ):
            raise ValueError("Unexpected FIFO word")
        slots.append(pins)
    if slots[0]["CLK"] != slots[1]["CLK"]:
        raise ValueError("Separate FIFO clocks")
    return {"Q": bits, "D": slots[0]["D"] + slots[1]["D"], "CLK": slots[0]["CLK"]}


def bind(top):
    drivers = index(top)
    nets = {k: v["bits"] for k, v in top["netnames"].items()}
    ports = {
        b for p in top["ports"].values() if p["direction"] == "input" for b in p["bits"]
    }

    def flop(name, width, rtl):
        bits = nets[name]
        _, cell, _ = drivers[bits[0]]
        pins = cell["connections"]
        params = cell["parameters"]
        if (
            len(bits) != width
            or cell["type"] != "$aldff"
            or pins["Q"] != bits
            or pins["AD"] != ["0"] * width
            or int(params["CLK_POLARITY"], 2) != 1
            or int(params["ALOAD_POLARITY"], 2) != 0
            or rtl not in cell["attributes"]["src"]
        ):
            raise ValueError(f"Unexpected FF {name}")
        return pins

    def stem(pin):
        (bit,) = pin
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Buffer loop")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    (source,) = [
        n
        for n in nets
        if re.fullmatch(r"u_rv_timer\.gen_harts\[\d+\]\.u_intr_hw\.intr_o", n)
    ]
    src = flop(source, 1, "prim_intr_hw.sv:41.")
    source = TOP + "." + source.removesuffix("intr_o") + "gen_flop_intr_output.intr_o"
    return drivers, nets, ports, flop, stem, source, src


def extract(top, fifo):
    drivers, nets, ports, flop, stem, source, src = bind(top)
    (timer,) = src["Q"]
    prog = ".gen_prog_data.u_prog."
    suffix = ".u_rd.u_mask_storage.gen_normal_fifo.storage" if fifo else prog + "mask_q"
    destinations = sorted(
        n
        for n in nets
        if n.startswith("u_flash_eflash.gen_flash_cores[") and n.endswith(suffix)
    )
    if len(destinations) != 2:
        raise ValueError("Expected both flash banks")
    for dest in destinations:
        base = dest.removesuffix(suffix)
        mult = base + ".u_scramble.u_mult."
        if fifo:
            target = storage(drivers, nets[dest])
            dest = dest.removesuffix("storage") + "gen_depth_gt1.storage"
        else:
            target = flop(dest, 64, "flash_phy_prog.sv:220.")
        phase = flop(mult + "cnt", 1, "prim_gf_mult.sv:100.")
        controls = [target]
        rd = base + ".u_rd."
        prefix = rd + "u_mask_storage.gen_normal_fifo."
        if fifo:
            controls += [
                flop(rd + "calc_req_o", 1, "flash_phy_rd.sv:487."),
                flop(prefix + "fifo_wptr", 2, "prim_fifo_sync.sv:97."),
            ]
        for ctrl in controls:
            for key in ("CLK", "ALOAD"):
                if key in ctrl and stem(phase[key]) != stem(ctrl[key]):
                    raise ValueError("Different clock or asynchronous load")
        for key in ("CLK", "ALOAD"):
            cone(drivers, ports, phase[key], timer)
        if stem(src["CLK"]) == stem(target["CLK"]):
            raise ValueError("Shared clock net")
        pins = {
            "live": nets[mult + "operand_a_i"],
            "advance": nets[mult + "req_i"],
            "cnt": phase["Q"],
            "previous": target["Q"],
        }
        if not candidate(drivers, pins["live"], timer):
            raise ValueError("Missing timer candidate at the live data cut")
        cut = {b for bits in pins.values() for b in bits}
        if len(cut) != 66 + len(target["Q"]) or timer in cut:
            raise ValueError("Unexpected boundary")
        outputs = {
            "d": target["D"],
            "cnt_d": phase["D"],
            "completed": nets[mult + "prod_d"],
        }
        if fifo:
            outputs.update(
                request=nets[rd + "calc_req_o"],
                ready=nets[rd + "u_mask_storage.wready_o"],
                slot=nets[prefix + "fifo_wptr"][:1],
                calc_ack=nets[rd + "calc_ack_i"],
            )
        else:
            for key, pin in (
                ("request", "calc_req_o"),
                ("req", "req_o"),
                ("ack", "ack_i"),
                ("ready", "calc_ack_i"),
            ):
                outputs[key] = nets[base + prog + pin]
        cells, regs = cone(
            drivers, cut, [bit for word in outputs.values() for bit in word], timer
        )
        pins["shared"] = sorted(regs)
        yield source, TOP + "." + dest, module(cells, pins, outputs)


def elaborate(out, filelist):
    files = filelist.read_text().splitlines()
    for row in (HERE / "sources.sha256").read_text().splitlines():
        digest, suffix = row.split()
        (path,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected RTL {suffix}")
    (out / "earlgrey.f").write_text(filelist.read_text())
    yosys(
        out,
        "elab",
        f"""read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f
flatten
write_json -noscopeinfo net.json
""",
    )


def prove(out, filelist=FILELIST, *, fifo=False):
    out.mkdir(parents=True, exist_ok=True)
    labels = out / "labels.csv"
    labels.unlink(missing_ok=True)
    elaborate(out, filelist)
    controls = [
        [f"{name}_0", f"{name}_1"] if fifo else [name]
        for name in ("early_diff", "load_change")
    ]
    rows = check(out, fifo, controls)
    with labels.open("w", newline="") as f:
        csv.writer(f, lineterminator="\n").writerows(
            [
                [
                    "source",
                    "dest",
                    "width",
                    "phase0_diff",
                    "phase1_diff",
                    *controls[0],
                    *controls[1],
                ],
                *rows,
            ]
        )


def check(out, fifo, controls):
    shutil.copy(HERE / ("fifo.sv" if fifo else "phase.sv"), out / "phase.sv")
    shutil.copy(HERE / ("fifo_miter.sv" if fifo else "miter.sv"), out / "miter.sv")
    normal = reduce_fixture(out, False, fifo)
    early = reduce_fixture(out, True, fifo)
    rows = []
    top = json.loads((out / "net.json").read_bytes())["modules"][TOP]
    for i, (src, dst, bank) in enumerate(extract(top, fifo)):
        (out / f"bank{i}.json").write_text(
            json.dumps({"modules": {"bank": bank, "early": early, "normal": normal}})
        )
        width = len(bank["ports"]["shared"]["bits"])
        # Set the phase before simplification. This removes the unused data
        # cone while checking both possible values of the local counter.
        for phase, checks in enumerate(controls):
            name = f"bank{i}_phase{phase}"
            probes = []
            witnesses = []
            for n, control in enumerate(checks):
                witness = out / (f"{name}_slot{n}.json" if fifo else f"{name}.json")
                witness.unlink(missing_ok=True)
                witnesses.append(witness)
                probes.append(
                    f"sat -set-def-inputs -falsify -prove {control} 0 -dump_json {witness.name}"
                )
            trials = "\n".join(probes)
            yosys(
                out,
                name,
                f"""read_json bank{i}.json
read_verilog -sv -D WIDTH={width} -D PHASE={phase} miter.sv
hierarchy -top miter
flatten
setundef -anyseq
opt -full
check -assert
sat -set-def-inputs -verify -prove bad 0
{trials}
""",
            )
            log = (out / f"{name}.log").read_text()
            if (
                log.count("SAT proof finished - no model found: SUCCESS!") != 1
                or log.count("SAT proof finished - model found: FAIL!") != len(checks)
                or not all(
                    any(
                        v["name"] == control and v["wave"].startswith("1")
                        for v in json.loads(witness.read_text())["signal"]
                    )
                    for control, witness in zip(checks, witnesses, strict=True)
                )
            ):
                raise ValueError("Incomplete SAT results")
        rows.append(
            [
                src,
                dst,
                len(bank["ports"]["previous"]["bits"]),
                "unsat",
                "unsat",
                *(["sat"] * (len(controls[0]) + len(controls[1]))),
            ]
        )
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument(
        "--fifo",
        action="store_true",
        help="Check read storage instead of program registers",
    )
    args = parser.parse_args()
    prove(args.out, fifo=args.fifo)
