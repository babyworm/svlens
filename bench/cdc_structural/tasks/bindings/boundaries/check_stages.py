"""Check lane-specific paths in the three Yosys netlists used by this fixture."""

import json
import re
import subprocess

from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import (
    check_lowered,
    yosys,
)

STAGES = {"noopt": "proc -noopt", "proc": "proc", "opt": "proc; opt"}


def roles(top, dest):
    def bit(signal):
        (wire,) = top["netnames"][signal]["bits"]
        return wire

    drivers = {}
    for cell in top["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind in ("$dff", "$sdff"):
            if int(cell["parameters"]["CLK_POLARITY"], 2) != 1:
                raise ValueError("Unexpected FF clock polarity")
            outputs = pins["Q"]
        elif kind in ("$mux", "$pmux", "$not", "$logic_not", "$xor", "$eq", "$reduce_or"):
            outputs = pins["Y"]
        else:
            raise ValueError(f"Unexpected gate {kind}")
        for lane, wire in enumerate(outputs):
            drivers[wire] = kind, pins, lane

    def ff(signal, clock):
        kind, pins, _ = drivers[bit(signal)]
        if kind not in ("$dff", "$sdff") or pins["CLK"] != [bit(clock)] or len(pins["Q"]) != 1:
            raise ValueError(f"Wrong FF for {signal}")
        return pins

    launches = {}
    for src in ("p", "t"):
        # opt may remove a launch FF with no remaining consumers.
        if src in top["netnames"]:
            if ff(src, "src_clk")["D"] != [bit(src + "_i")]:
                raise ValueError(f"Wrong launch wiring for {src}")
            launches[bit(src)] = src
    if bit(dest) in ("0", "1"):
        # opt can remove an FF with constant D. The netlist replay still
        # verifies the value and the original pin labels must both be absent.
        return {"p": "absent", "t": "absent"}
    receiver = ff(dest, "dst_clk")
    stack = [(receiver["D"][0], False)] + [(v, True) for v in receiver.get("SRST", [])]
    paths = {"p": set(), "t": set()}
    visited = set()
    while stack:
        wire, control = stack.pop()
        if wire in ("0", "1", "x") or (wire, control) in visited:
            continue
        visited.add((wire, control))
        if wire in launches:
            paths[launches[wire]].add("control" if control else "data")
            continue
        kind, pins, lane = drivers[wire]
        if "Q" in pins:
            # The unassigned automatic local in complementary_if can be
            # represented by a dummy FF whose D is permanently unknown.
            if kind == "$dff" and pins["D"][lane] == "x":
                continue
            raise ValueError(f"Unrecognized launch FF at {wire}")
        width = len(pins["Y"])
        for port, bits in pins.items():
            if port == "Y":
                continue
            if port in ("A", "B") and kind in ("$mux", "$pmux", "$not", "$xor"):
                # A pmux concatenates the B words. Visit this same bit in
                # each word, keeping all selectors and comparison operands.
                bits = bits[lane::width]
            stack.extend((v, control or port == "S") for v in bits)
    return {s: "both" if len(kinds) == 2 else next(iter(kinds), "absent") for s, kinds in paths.items()}


def check_stages(case, observed, tmp, counts):
    (tmp / "top.sv").write_text(case.rtl)
    commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "design -save raw"]
    for stage, command in STAGES.items():
        commands.extend(
            [
                "design -load raw",
                command,
                "check -assert",
                f"write_json {stage}.json",
                f"write_verilog -noattr {stage}.sv",
            ]
        )
    yosys(tmp, "; ".join(commands))
    for stage in STAGES:
        top = json.loads((tmp / f"{stage}.json").read_text())["modules"]["top"]
        for dest, expected in case.stage_roles[stage].items():
            found = roles(top, dest)
            if found != expected:
                raise ValueError(f"{case.name}.{dest} {stage}: expected {expected}, got {found}")
            counts[stage] += sum(role != "absent" for role in found.values())
        check_lowered(case, observed, stage, tmp, counts)


def check_undriven(case, tmp):
    (tmp / "top.sv").write_text(case.rtl)
    script = "read_verilog -sv top.sv; hierarchy -check -top top; proc; check -assert"
    run = subprocess.run(
        ["yosys", "-q", "-p", script], cwd=tmp, text=True, capture_output=True, timeout=20, check=False
    )
    log = run.stdout + run.stderr
    if run.returncode != 1 or not re.search(r"\.v\s*\[1\] is used but has no driver", log):
        raise ValueError(f"Expected an undriven high lane in {case.name}: {log}")
