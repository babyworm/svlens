"""Check correlated address labels independently of svlens."""

import argparse
import json
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[6]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_dynamic_index import (
    verify_cases,
)
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.designs import (
    Sample,
    cases,
)

LABELS = Path(__file__).with_name("labels.csv")


def verify(out):
    suite = list(cases())
    report = verify_cases(out, suite, LABELS, raw_address=False)
    compared = 0
    for case in suite:
        if case.site == "inline":
            continue
        captures = (out / case.name / "top.txt").read_bytes()
        reference = out / Sample("inline", case.mode).name / "top.txt"
        if captures != reference.read_bytes():
            raise ValueError(f"{case.name}: captures differ from inline translation")
        compared += len(captures.splitlines())
    report["checked"]["inline_comparisons"] = compared
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Preserve RTL, stimuli, traces and SAT logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
