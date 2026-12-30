"""Verify runtime addresses and write priority with simulation and SAT."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .address_overlay import cases
    from .check_dynamic_index import verify_cases
else:
    from address_overlay import cases
    from check_dynamic_index import verify_cases


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    labels = Path(__file__).with_name("address_overlay_labels.csv")
    with TemporaryDirectory() as tmp:
        report = verify_cases(args.save or Path(tmp), cases(), labels)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
