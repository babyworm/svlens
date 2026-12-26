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


def reduce_fixture(out, early):
    name = "early" if early else "normal"
    yosys(
        out,
        name,
        f"""read_verilog -sv phase.sv
chparam -set EARLY {int(early)} hold_flash
proc
write_json {name}.json
""",
    )
    m = json.loads((out / f"{name}.json").read_bytes())["modules"]["hold_flash"]
    drivers = index(m)
    nets = {k: v["bits"] for k, v in m["netnames"].items()}
    pins = {
        n: nets[n]
        for n in (
            "cnt",
            "mask_q",
            "intr_o",
            "live_low_i",
            "live_high_i",
            "completed_i",
            "request",
            "blocked",
            "advance",
        )
    }
    outputs = {
        n + "_d": drivers[nets[n][0]][1]["connections"]["D"] for n in ("mask_q", "cnt")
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


def extract(top):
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
    (timer,) = src["Q"]
    source = TOP + "." + source.removesuffix("intr_o") + "gen_flop_intr_output.intr_o"
    prog = ".gen_prog_data.u_prog."
    destinations = sorted(
        n
        for n in nets
        if n.startswith("u_flash_eflash.gen_flash_cores[")
        and n.endswith(prog + "mask_q")
    )
    if len(destinations) != 2:
        raise ValueError("Expected both flash banks")
    for dest in destinations:
        base = dest.split(prog)[0]
        mult = base + ".u_scramble.u_mult."
        target = flop(dest, 64, "flash_phy_prog.sv:220.")
        phase = flop(mult + "cnt", 1, "prim_gf_mult.sv:100.")
        for key in ("CLK", "ALOAD"):
            if stem(phase[key]) != stem(target[key]):
                raise ValueError("Different clock or asynchronous load")
            cone(drivers, ports, target[key], timer)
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
        if len(cut) != 130 or timer in cut:
            raise ValueError("Unexpected boundary")
        outputs = {
            "d": target["D"],
            "cnt_d": phase["D"],
            "completed": nets[mult + "prod_d"],
        }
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


def prove(out, filelist=FILELIST):
    out.mkdir(parents=True, exist_ok=True)
    labels = out / "labels.csv"
    labels.unlink(missing_ok=True)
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
    rows = check(out)
    with labels.open("w", newline="") as f:
        csv.writer(f, lineterminator="\n").writerows(
            [
                [
                    "source",
                    "dest",
                    "width",
                    "phase0_diff",
                    "phase1_diff",
                    "early_diff",
                    "load_change",
                ],
                *rows,
            ]
        )


def check(out):
    shutil.copy(HERE / "phase.sv", out)
    shutil.copy(HERE / "miter.sv", out)
    normal = reduce_fixture(out, False)
    early = reduce_fixture(out, True)
    rows = []
    top = json.loads((out / "net.json").read_bytes())["modules"][TOP]
    for i, (src, dst, bank) in enumerate(extract(top)):
        (out / f"bank{i}.json").write_text(
            json.dumps({"modules": {"bank": bank, "early": early, "normal": normal}})
        )
        width = len(bank["ports"]["shared"]["bits"])
        # Set the phase before simplification. This removes the unused data
        # cone while checking both possible values of the local counter.
        for phase, control in enumerate(("early_diff", "load_change")):
            name = f"bank{i}_phase{phase}"
            witness = out / f"{name}.json"
            witness.unlink(missing_ok=True)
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
sat -set-def-inputs -falsify -prove {control} 0 -dump_json {name}.json
""",
            )
            log = (out / f"{name}.log").read_text()
            if (
                log.count("SAT proof finished - no model found: SUCCESS!") != 1
                or log.count("SAT proof finished - model found: FAIL!") != 1
                or not any(
                    v["name"] == control and v["wave"].startswith("1")
                    for v in json.loads(witness.read_text())["signal"]
                )
            ):
                raise ValueError("Incomplete SAT results")
        rows.append([src, dst, 64, "unsat", "unsat", "sat", "sat"])
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    prove(parser.parse_args().out)
