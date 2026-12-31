"""Measure the scored FF pairs and the separate copy-out controls."""

import argparse
import csv
import json
import sys
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.check_dynamic_index import (
    testbench,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.check_labels import (
    check_pins,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.copyout.designs import (
    cases,
    controls,
)

LABELS = Path(__file__).with_name("labels.csv")
SEQUENCE = ("010", "110", "001", "100", "011")


def readers(site):
    # This Slang frontend does not support inout task arguments.
    return ("native",) if site.startswith("inout_") else ("native", "slang")


def sequence(cwd, design):
    oracle.run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", design + ".sv", "tb.sv")
    log = oracle.run(cwd, "vvp", "sim")
    (cwd / "sim").unlink()
    (cwd / (design + ".txt")).write_text(log)
    rows = [row.split() for row in log.splitlines()]
    if [(v, s) for v, s, _ in rows] != [(v, v) for v in SEQUENCE]:
        raise ValueError(f"{cwd.name}: incomplete stimulus")
    if any(len(value) != 2 or set(value) - set("01xz") for _, _, value in rows):
        raise ValueError(f"{cwd.name}: malformed captures")
    return [value for _, _, value in rows]


def check_controls(out):
    traces = {}
    for sample in controls():
        cwd = out / sample.site
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(sample.rtl)
        (cwd / "inputs.mem").write_text("\n".join(SEQUENCE) + "\n")
        (cwd / "tb.sv").write_text(testbench(3, len(SEQUENCE), "inputs.mem"))
        results = {"rtl": sequence(cwd, "top")}
        for frontend in readers(sample.site):
            plugin = ("-m", "slang") if frontend == "slang" else ()
            read = "read_slang --top top" if plugin else "read_verilog -sv"
            script = f"{read} top.sv; hierarchy -top top; proc; check -assert; write_verilog -noattr {frontend}.sv"
            log = oracle.run(cwd, "yosys", "-Q", "-T", *plugin, "-p", script)
            (cwd / (frontend + ".log")).write_text(log)
            results[frontend] = sequence(cwd, frontend)
        expected = {
            "out_unseeded": ["x0", "10", "x1", "00", "x1"],
            "inout_unseeded": ["x0", "10", "11", "00", "01"],
        }.get(sample.site)
        if expected and results["rtl"] != expected:
            raise ValueError(f"{sample.site}: expected {expected}, got {results}")
        # Lowering can resolve an unknown to a binary value. Aliased outputs
        # are reported verbatim so a frontend's ordering cannot set the label.
        if expected and any(
            a != "x" and a != b
            for trace in results.values() for a, b in zip("".join(expected), "".join(trace))
        ):
            raise ValueError(f"{sample.site}: a defined capture changed: {results}")
        if not expected and any(
            q not in (t, u) or snapshot != t
            for trace in results.values() for (_, t, u), (q, snapshot) in zip(SEQUENCE, trace)
        ):
            raise ValueError(f"{sample.site}: copy-out changed the unrelated output or lost both values")
        traces[sample.site] = results
    return traces


def verify(out):
    suite = list(cases())
    with LABELS.open(newline="") as stream:
        if list(csv.reader(stream)) != [list(oracle.FIELDS)] + [list(row) for case in suite for row in case.labels]:
            raise ValueError("labels.csv disagrees with copy-out labels")
    counts = Counter()
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        (cwd / "tb.sv").write_text(oracle.testbench())
        oracle.replay(cwd, case, "top.sv")
        counts.update(designs=1, rtl=len(oracle.VECTORS))
        for frontend in readers(case.site):
            oracle.synthesize(cwd, case, frontend, pins=check_pins)
            counts[frontend + "_proofs"] += len(oracle.BINARY)
            for stage in ("proc", "synth"):
                name = frontend + "_" + stage
                counts[name + "_xz_diffs"] += oracle.replay(cwd, case, name + ".sv")
                counts[name + "_binary"] += len(oracle.BINARY)
    return {"checked": dict(counts), "unscored": check_controls(out)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
