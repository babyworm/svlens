"""Compare lowered pins and binary next-state functions with independent labels."""

import argparse
import csv
import json
import sys
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import run
from bench.cdc_structural.tasks.guard_domains.logic.designs import KINDS, cases


def labels():
    with Path(__file__).with_name("labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if tuple(row["kind"] for row in rows) != KINDS:
        raise ValueError("Missing or repeated selector labels")
    return {row["kind"]: row for row in rows}


def check_pins(path, case, row):
    mod = json.loads(path.read_text())["modules"]["top"]
    wires = {name: net["bits"] for name, net in mod["netnames"].items()}
    if row["stages"] == "0":
        if any(wires[name] != ["0"] for name in ("stage1", "stage2", "q")):
            raise ValueError(f"{case.name}: expected a constant zero")
        return
    drivers = {bit: cell for cell in mod["cells"].values()
               for port, direction in cell["port_directions"].items() if direction == "output"
               for bit in cell["connections"][port]}

    def d_pin(name, clock, edge="posedge"):
        ff = drivers[wires[name][0]]
        pins, params = ff["connections"], ff["parameters"]
        if (pins.get("Q") != wires[name] or pins["CLK"] != wires[clock]
                or int(params["CLK_POLARITY"], 2) != int(edge == "posedge")):
            raise ValueError(f"{case.name}: wrong clock on {name}")
        if row["reset"] == "async" and name in ("stage1", "stage2"):
            # Slang can retain a constant asynchronous load before opt.
            clear = (ff["type"] == "$adff" and pins["ARST"] == wires["mode_i"]
                     and int(params["ARST_POLARITY"], 2) == int(params["ARST_VALUE"], 2) == 0)
            load = (ff["type"] == "$aldff" and pins["ALOAD"] == wires["mode_i"]
                    and int(params["ALOAD_POLARITY"], 2) == 0 and pins["AD"] == ["0"])
            if not (clear or load):
                raise ValueError(f"{case.name}: wrong async reset on {name}")
        elif ff["type"] != "$dff":
            raise ValueError(f"{case.name}: unexpected load on {name}")
        return pins["D"]

    if d_pin("src", "src_clk") != wires["src_i"]:
        raise ValueError(f"{case.name}: wrong source")
    if row["sel_clock"] != "-" and d_pin("sel", row["sel_clock"], row["sel_edge"]) != wires["sel_i"]:
        raise ValueError(f"{case.name}: wrong selector")
    if row["extra"] == "other" and d_pin("other", "ctrl_clk") != wires["other_i"]:
        raise ValueError(f"{case.name}: wrong second selector")
    first = d_pin("stage1", "dst_clk")
    if row["kind"] == "on" and first != wires["src"]:
        raise ValueError(f"{case.name}: expected a direct copy")
    second = d_pin("stage2", "dst_clk")
    if row["reset"] == "sync":
        mux = drivers[second[0]]
        expected = {"A": ["0"], "B": wires["stage1"], "S": wires["mode_i"], "Y": second}
        if mux["type"] != "$mux" or mux["connections"] != expected:
            raise ValueError(f"{case.name}: wrong synchronous reset mux")
    elif second != wires["stage1"]:
        raise ValueError(f"{case.name}: wrong second stage")
    if wires["q"] != wires["stage2"]:
        buf = drivers[wires["q"][0]]
        if buf["type"] != "$buf" or buf["connections"]["A"] != wires["stage2"]:
            raise ValueError(f"{case.name}: wrong output")


def queries(case, row):
    if row["kind"] in ("on", "off"):
        return
    values = range(1 << case.width)
    sel = values if row["sel_clock"] != "-" else (None,)
    extra = values if row["extra"] != "-" else (None,)
    table = row[f"pass{case.width}"]
    for (value, other), keep in zip(product(sel, extra), table, strict=True):
        for src in (0, 1):
            init = f"-set-init src {src}"
            if value is not None:
                init += f" -set-init sel {value}"
            if other is not None:
                init += f" -set-init other {other}" if row["extra"] == "other" else f" -set sel_i {other}"
            if row["reset"] != "-":
                init += " -set mode_i 1"
            yield f"sat -seq 2 {init} -prove-skip 1 -prove stage1 {src * int(keep)} -verify"
    if row["reset"] != "-":
        yield "sat -seq 2 -set mode_i 0 -prove-skip 1 -prove stage1 0 -prove q 0 -verify"


def verify_case(work, case, row, frontend):
    slang = frontend == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    script = [f"{read} top.sv", "hierarchy -top top", "proc", "opt_expr"]
    if case.kind in ("on", "off"):
        script.append("opt")
    script.extend(["check -assert", f"write_json {frontend}.json"])
    if row["reset"] == "async":
        script.append("async2sync")
    proofs = list(queries(case, row))
    (work / f"{frontend}.ys").write_text("\n".join(script + proofs) + "\n")
    log = run(work, "yosys", "-Q", "-T", *(["-m", "slang"] if slang else []), f"{frontend}.ys")
    (work / f"{frontend}.log").write_text(log)
    check_pins(work / f"{frontend}.json", case, row)
    if log.count("SAT proof finished - no model found: SUCCESS!") != len(proofs):
        raise ValueError(f"{case.name}: incomplete proofs")
    return len(proofs)


def verify(out):
    inventory = labels()
    counts = Counter()
    for case in cases():
        work = out / case.name
        work.mkdir(parents=True, exist_ok=True)
        (work / "top.sv").write_text(case.rtl)
        counts["circuits"] += 1
        for frontend in ("native", "slang"):
            counts["sat"] += verify_case(work, case, inventory[case.kind], frontend)
            counts["netlists"] += 1
    return dict(counts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, Yosys scripts, netlists and proofs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
