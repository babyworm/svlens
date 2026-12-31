"""Verify forwarded selector values and write priority with simulation and SAT."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .check_dynamic_index import verify_cases
    from .local_index import cases
else:
    from check_dynamic_index import verify_cases
    from local_index import cases


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    labels = Path(__file__).with_name("local_index_labels.csv")
    with TemporaryDirectory() as tmp:
        report = verify_cases(args.save or Path(tmp), cases(), labels, raw_address=False)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
