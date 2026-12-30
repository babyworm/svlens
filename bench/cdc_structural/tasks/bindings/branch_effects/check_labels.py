"""Independently check the fixed labels with simulators and synthesis."""

import argparse
import csv
import json
import subprocess
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .designs import SOURCES, TARGETS, cases, lane_cases
else:
    from designs import SOURCES, TARGETS, cases, lane_cases

FIELDS = ("case", "source", "dest", "launch_clock", "capture_clock", "role", "alert")
LABELS = Path(__file__).with_name("labels.csv")
VECTORS = tuple(map("".join, product("01xz", repeat=3)))
BINARY = tuple(map("".join, product("01", repeat=3)))


def run(cwd, *args):
    result = subprocess.run(args, check=False, cwd=cwd, text=True, capture_output=True, timeout=30)
    if result.returncode:
        raise ValueError(f"{cwd.name}: {args} failed\n{result.stdout[-800:]}\n{result.stderr[-800:]}")
    return result.stdout


def testbench():
    lines = [
        """module tb;
    logic a, b, x, y, z;
    wire p, t, u, q, snapshot;
    top dut(a, b, x, y, z, p, t, u, q, snapshot);
    initial begin
        a = 0; b = 0;"""
    ]
    for bits in VECTORS:
        # A second edge captures the new p and t in same-clock controls.
        lines.append(
            f"        {{x,y,z}} = 3'b{bits}; #1 a=1; #1 a=0; #1 b=1; #1 b=0; #1 b=1; #1 b=0;"
            f' $display("{bits} %b %b", {{p,t,u}}, {{q,snapshot}});'
        )
    return "\n".join(lines + ["    end", "endmodule", ""])


def replay_differences(cwd, case, design, sources, vectors, binary):
    run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", design, "tb.sv")
    log = run(cwd, "vvp", "sim")
    (cwd / "sim").unlink()
    (cwd / design).with_suffix(".txt").write_text(log)
    rows = {}
    differences = []
    binary = frozenset(binary)
    for line in log.splitlines():
        bits, launches, observed = line.split()
        expected = case.expected(*bits)
        if launches != bits or bits in rows:
            raise ValueError(f"{case.name}: wrong stimulus {line}")
        if observed != expected:
            if design == "top.sv" or bits in binary:
                raise ValueError(f"{case.name}: {design}: {line}, expected {expected}")
            differences.append(bits)
        rows[bits] = observed
    if tuple(rows) != vectors:
        raise ValueError(f"{case.name}: incomplete capture")
    for j, dst in enumerate(TARGETS):
        live = {
            source
            for i, source in enumerate(sources)
            if any(rows[v][j] != rows[v[:i] + "1" + v[i + 1 :]][j] for v in binary if v[i] == "0")
        }
        required = {source for source, role in case.pin_roles[dst].items() if role != "absent"}
        if live != required:
            raise ValueError(f"{case.name}: {design} {dst} influenced by {live}, expected {required}")
    return differences


def replay(cwd, case, design):
    return len(replay_differences(cwd, case, design, SOURCES, VECTORS, BINARY))


def register_pins(cwd, case, frontend, sources):
    mod = json.loads((cwd / (frontend + ".json")).read_text())["modules"]["top"]
    wires = {name: info["bits"][0] for name, info in mod["ports"].items()}
    drivers = {
        wire: (cell, lane)
        for cell in mod["cells"].values()
        for pin, direction in cell["port_directions"].items()
        if direction == "output"
        for lane, wire in enumerate(cell["connections"][pin])
    }

    def d_pin(signal, clock):
        ff, lane = drivers[wires[signal]]
        conn = ff["connections"]
        if (
            ff["type"] != "$dff"
            or conn["CLK"] != [wires[clock]]
            or ff["parameters"]["CLK_POLARITY"][-1] != "1"
        ):
            raise ValueError(f"{case.name}: unexpected FF or clock at {signal}")
        return conn["D"][lane]

    for source in sources:
        if d_pin(source, case.clock(source)) != wires[source + "_i"]:
            raise ValueError(f"{case.name}: wrong launch pin at {source}")
    launches = {wires[k]: k for k in sources}
    captures = {dst: d_pin(dst, "dst_clk") for dst in TARGETS}
    return drivers, launches, captures


def check_pins(cwd, case, frontend):
    drivers, launches, captures = register_pins(cwd, case, frontend, SOURCES)
    for dst, pins in case.pin_roles.items():
        todo = [(captures[dst], "data")]
        seen, live = set(), set()
        while todo:
            wire, role = todo.pop()
            if not isinstance(wire, int) or (wire, role) in seen:
                continue
            seen.add((wire, role))
            if wire in launches:
                live.add((launches[wire], role))
                continue
            cell, lane = drivers[wire]
            if cell["type"] not in ("$mux", "$not", "$logic_not", "$buf", "$eq", "$eqx"):
                raise ValueError(f"{case.name}: unexpected cell at {dst}: {cell}")
            for pin, bits in cell["connections"].items():
                if cell["port_directions"][pin] == "input":
                    # Yosys may pack adjacent choices into one mux. Only the
                    # corresponding data lane and its select can reach this FF.
                    if cell["type"] == "$mux" and pin in ("A", "B"):
                        bits = [bits[lane]]
                    todo.extend((bit, "control" if pin == "S" else role) for bit in bits)
        expected = {(s, role) for s, role in pins.items() if role != "absent"}
        if live != expected:
            raise ValueError(f"{case.name}: {frontend} {dst}: {live} != {expected}")


def synthesize(cwd, case, frontend, *, sources=SOURCES, binary=BINARY, lower=(), pins=check_pins):
    read = "read_slang --top top" if frontend == "slang" else "read_verilog -sv"
    script = [
        f"{read} top.sv",
        "hierarchy -top top",
        "proc",
        "check -assert",
        f"write_json {frontend}.json",
        *lower,
        f"write_verilog -noattr {frontend}_proc.sv",
    ]
    # Pin clocks independently. SAT advances every FF by one abstract step.
    for bits in binary:
        initial = " ".join(f"-set-init {s} {v}" for s, v in zip(sources, bits))
        proof = " ".join(f"-prove {s} {v}" for s, v in zip(TARGETS, case.expected(*bits)))
        script.append(f"sat -seq 2 {initial} -prove-skip 1 {proof} -verify")
    script.extend(["synth -top top", "check -assert", f"write_verilog -noattr {frontend}_synth.sv"])
    (cwd / (frontend + ".ys")).write_text("\n".join(script) + "\n")
    plugin = ["-m", "slang"] if frontend == "slang" else []
    log = run(cwd, "yosys", "-Q", "-T", *plugin, frontend + ".ys")
    (cwd / (frontend + ".log")).write_text(log)
    if log.count("SAT proof finished - no model found: SUCCESS!") != len(binary):
        raise ValueError(f"{case.name}: incomplete SAT proofs ({frontend})")
    return pins(cwd, case, frontend)


def verify(out, suite=None, labels=LABELS):
    suite = [*cases(), *lane_cases()] if suite is None else list(suite)
    with labels.open(newline="") as stream:
        if list(csv.reader(stream)) != [list(FIELDS)] + [list(row) for case in suite for row in case.labels]:
            raise ValueError(f"{labels.name} and generated labels disagree")
    counts = Counter()
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        (cwd / "tb.sv").write_text(testbench())
        replay(cwd, case, "top.sv")
        counts.update(designs=1, rtl=len(VECTORS))
        for frontend in ("slang", "native"):
            synthesize(cwd, case, frontend)
            counts[frontend + "_proofs"] += len(BINARY)
            for stage in ("proc", "synth"):
                name = frontend + "_" + stage
                counts[name + "_xz_diffs"] += replay(cwd, case, name + ".sv")
                counts[name + "_binary"] += len(BINARY)
    return dict(counts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        counts = verify(args.save or Path(tmp))
    print(json.dumps(counts, indent=2))


if __name__ == "__main__":
    main()
