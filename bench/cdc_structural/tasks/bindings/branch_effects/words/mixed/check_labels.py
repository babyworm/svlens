"""Check task body effects and copy-out independently of CDC reports."""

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
from bench.cdc_structural.tasks.bindings.branch_effects.words.copyout.check_labels import (
    SEQUENCE,
    sequence,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.mixed.designs import (
    Sample,
    cases,
    controls,
)

LABELS = Path(__file__).with_name("labels.csv")


def check_duplicates(out):
    traces = {}
    for sample in controls():
        cwd = out / sample.site
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(sample.rtl)
        (cwd / "inputs.mem").write_text("\n".join(SEQUENCE) + "\n")
        (cwd / "tb.sv").write_text(testbench(3, len(SEQUENCE), "inputs.mem"))
        results = {"rtl": sequence(cwd, "top")}
        for frontend in ("native", "slang"):
            plugin = ("-m", "slang") if frontend == "slang" else ()
            read = "read_slang --top top" if plugin else "read_verilog -sv"
            script = f"{read} top.sv; hierarchy -top top; proc; check -assert; write_verilog -noattr {frontend}.sv"
            log = oracle.run(cwd, "yosys", "-Q", "-T", *plugin, "-p", script)
            (cwd / (frontend + ".log")).write_text(log)
            results[frontend] = sequence(cwd, frontend)
        # Both formals name b. Do not impose a copy order on the readers.
        for trace in results.values():
            if any(q != p or s not in (p, u) for (p, _, u), (q, s) in zip(SEQUENCE, trace)):
                raise ValueError(f"{sample.site}: unexpected captures {trace}")
        traces[sample.site] = results
    return traces


def check_original(out):
    """Two RTL receivers disappear together when their XOR is optimized."""
    top = "task_branch_outputs"
    work = out / top
    work.mkdir(parents=True, exist_ok=True)
    (work / "top.sv").write_bytes((LABELS.parents[7] / "tests/cdc/basic" / (top + ".sv")).read_bytes())
    for name, read in (("native", "read_verilog -sv"), ("slang", f"read_slang --top {top}")):
        plugin = ["-m", "slang"] if name == "slang" else []
        steps = [f"{read} top.sv", f"hierarchy -top {top}", "proc", "check -assert", f"write_json {name}.json",
                 "sat -seq 2 -prove ox[4] 0 -prove-skip 1 -verify", "opt", f"write_json {name}_opt.json"]
        log = oracle.run(work, "yosys", "-Q", "-T", *plugin, "-p", "; ".join(steps))
        (work / (name + ".log")).write_text(log)
        module = json.loads((work / (name + ".json")).read_text())["modules"][top]
        bits = {key: net["bits"] for key, net in module["netnames"].items()}
        if bits["m_w"] == bits["q_modw"]:
            raise ValueError(f"{name}: receivers already merged after proc")
        for target, source, clock in (("a10", "d", "clk_a10"), ("m_w", "a10", "clk_b"), ("q_modw", "a10", "clk_b")):
            driver, = (cell for cell in module["cells"].values()
                       if cell["type"] == "$dff" and cell["connections"]["Q"] == bits[target])
            pins = driver["connections"]
            if (pins["D"] != bits[source] or pins["CLK"] != bits[clock]
                    or int(driver["parameters"]["CLK_POLARITY"], 2) != 1):
                raise ValueError(f"{name}: wrong driver for {target}")
        after = json.loads((work / (name + "_opt.json")).read_text())["modules"][top]
        if after["ports"]["ox"]["bits"][4] != "0":
            raise ValueError(f"{name}: expected a constant XOR after opt")


def verify(out):
    suite = list(cases())
    with LABELS.open(newline="") as stream:
        if list(csv.reader(stream)) != [list(oracle.FIELDS)] + [list(row) for case in suite for row in case.labels]:
            raise ValueError("labels.csv disagrees with mixed task labels")
    check_original(out)
    counts = Counter(original_ff_pins=6, original_xor_proofs=2)
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        (cwd / "tb.sv").write_text(oracle.testbench())
        oracle.replay(cwd, case, "top.sv")
        counts.update(designs=1, rtl=len(oracle.VECTORS))
        # This Slang frontend rejects inout task arguments.
        for frontend in (("native",) if case.site == "same_inout" else ("native", "slang")):
            oracle.synthesize(cwd, case, frontend, pins=check_pins)
            counts[frontend + "_proofs"] += len(oracle.BINARY)
            for stage in ("proc", "synth"):
                name = frontend + "_" + stage
                counts[name + "_xz_diffs"] += oracle.replay(cwd, case, name + ".sv")
                counts[name + "_binary"] += len(oracle.BINARY)
    for first, *others in (
        ("plain", "blocking", "chained", "same", "same_late"),
        ("before", "input_alias"),
        ("output_input", "same_snapshot"),
    ):
        expected = (out / Sample(first).name / "top.txt").read_bytes()
        for other in others:
            if (out / Sample(other).name / "top.txt").read_bytes() != expected:
                raise ValueError(f"{first} and {other} disagree")
            counts["equivalent_captures"] += len(oracle.VECTORS)
    return {"checked": dict(counts), "unscored": check_duplicates(out)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
