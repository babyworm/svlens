"""Verify both destination FFs with Icarus and Yosys."""

import argparse
import csv
import json
import sys
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[6]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.words.designs import (
    Sample,
    cases,
)

LABELS = Path(__file__).with_name("labels.csv")


def check_pins(cwd, case, frontend):
    drivers, launches, captures = oracle.register_pins(cwd, case, frontend, case.sources)
    if len(launches) != len(case.sources) or len(set(captures.values())) != len(oracle.TARGETS):
        raise ValueError(f"{case.name}: merged launch or capture pins")
    for dst, wire in captures.items():
        paths = {s: set() for s in case.sources}
        stack, seen = [(wire, "data")], set()
        while stack:
            bit, role = stack.pop()
            if not isinstance(bit, int) or (bit, role) in seen:
                continue
            seen.add((bit, role))
            if bit in launches:
                paths[launches[bit]].add(role)
                continue
            cell, lane = drivers[bit]
            pins = cell["connections"]
            if cell["type"] not in ("$mux", "$pmux", "$not", "$logic_not"):
                raise ValueError(f"{case.name}: unexpected cell on {dst}: {cell['type']}")
            # A pmux packs one B word per selector. Stay on this lane of each word.
            for port in ("A", "B"):
                stack.extend((value, role) for value in pins.get(port, [])[lane::len(pins["Y"])])
            stack.extend((value, "control") for value in pins.get("S", []))
        roles = {s: "both" if len(r) == 2 else next(iter(r), "absent") for s, r in paths.items()}
        if roles != case.pin_roles[dst]:
            raise ValueError(f"{case.name}: {frontend} {dst} roles {roles} != {case.pin_roles[dst]}")


def verify(out):
    suite = list(cases())
    with LABELS.open(newline="") as stream:
        if list(csv.reader(stream)) != [list(oracle.FIELDS)] + [list(row) for case in suite for row in case.labels]:
            raise ValueError("labels.csv and generated word labels disagree")
    counts = Counter()
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        (cwd / "tb.sv").write_text(oracle.testbench())
        oracle.replay(cwd, case, "top.sv")
        counts.update(designs=1, rtl=len(oracle.VECTORS))
        # Slang rejects task inout arguments. Keep the native proof for this case.
        for frontend in (("native",) if case.site == "inout" else ("native", "slang")):
            oracle.synthesize(cwd, case, frontend, pins=check_pins)
            counts[frontend + "_proofs"] += len(oracle.BINARY)
            for stage in ("proc", "synth"):
                name = frontend + "_" + stage
                counts[name + "_xz_diffs"] += oracle.replay(cwd, case, name + ".sv")
                counts[name + "_binary"] += len(oracle.BINARY)
    reference = (out / Sample("inline").name / "top.txt").read_bytes()
    for case in suite:
        if case.site in ("inline", "binary", "old_guard", "old_rhs", "double_copy"):
            continue
        if (out / case.name / "top.txt").read_bytes() != reference:
            raise ValueError(f"{case.name}: different captures from inline assignments")
        counts["inline_comparisons"] += len(oracle.VECTORS)
    return dict(counts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
