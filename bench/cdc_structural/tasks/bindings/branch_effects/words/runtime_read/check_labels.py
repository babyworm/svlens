"""Check runtime word reads in RTL, proc and synthesized gates."""

import argparse
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.check_dynamic_index import (
    verify_cases,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.runtime_read.designs import (
    cases,
)

SELECTS = ("$shiftx", "$shift", "$bmux")


def check_pins(cwd, case, frontend):
    """Every labeled pin must exist. Return the pins that only the netlist has."""
    drivers, launches, captures = oracle.register_pins(cwd, case, frontend, case.sources)
    extras = []
    for dst, pins in case.pin_roles.items():
        todo, seen, live = [(captures[dst], "data")], set(), set()
        while todo:
            item = todo.pop()
            wire, role = item
            if not isinstance(wire, int) or item in seen:
                continue
            seen.add(item)
            if wire in launches:
                live.add((launches[wire], role))
                continue
            cell, lane = drivers[wire]
            kind, conn = cell["type"], cell["connections"]
            if kind in SELECTS:
                select = "S" if kind == "$bmux" else "B"
                todo.extend((bit, role) for bit in conn["A"])
            elif kind == "$mux":
                select = "S"
                todo.extend((conn[pin][lane], role) for pin in "AB")
            elif kind in ("$sub", "$add", "$neg", "$pos"):
                select = None
                todo.extend((bit, role) for pin in "AB" for bit in conn.get(pin, ()))
            else:
                raise ValueError(f"{case.name}: unexpected {kind} on {dst}")
            if select:
                todo.extend((bit, "control") for bit in conn[select])
        expected = {(s, role) for s, role in pins.items() if role != "absent"}
        if expected - live:
            raise ValueError(f"{case.name}: {frontend} {dst}: {live} != {expected}")
        extras.extend(f"{s}->{dst}" for s, _ in sorted(live - expected))
    return extras


def verify(out):
    labels = Path(__file__).with_name("labels.csv")
    return verify_cases(out, cases(), labels, raw_address=False, pins=check_pins)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
