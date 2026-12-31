"""Check shared selector updates against Icarus, both Yosys frontends and inline RTL."""

import argparse
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[6]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_dynamic_index import (
    verify_cases,
)
from bench.cdc_structural.tasks.bindings.branch_effects.shared_updates.designs import (
    SharedUpdate,
    cases,
)


def verify(out):
    suite = list(cases())
    labels = Path(__file__).with_name("labels.csv")
    report = verify_cases(out, suite, labels, raw_address=False)
    compared = 0
    for case in suite:
        if case.site == "inline":
            continue
        baseline = out / SharedUpdate("inline", case.mode).name / "top.txt"
        captures = out / case.name / "top.txt"
        if baseline.read_bytes() != captures.read_bytes():
            raise ValueError(f"{case.name}: captures differ from the inline update")
        compared += len(captures.read_bytes().splitlines())
    report["checked"]["inline_comparisons"] = compared
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, captures and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
