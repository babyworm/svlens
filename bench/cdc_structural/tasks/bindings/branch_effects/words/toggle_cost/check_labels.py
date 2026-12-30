"""Run the branch-effects RTL, pin, SAT and post-synthesis checks."""

import argparse
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.tasks.bindings.branch_effects import check_labels as oracle
from bench.cdc_structural.tasks.bindings.branch_effects.words.toggle_cost.designs import (
    cases,
)


def verify(out):
    return oracle.verify(out, list(cases()), Path(__file__).with_name("labels.csv"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep each RTL module, trace, netlist and proof log")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
