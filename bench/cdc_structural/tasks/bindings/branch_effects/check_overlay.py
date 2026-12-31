"""Check every reassembled lane with Icarus and both Yosys frontends."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_labels as oracle
    from .overlay import cases
else:
    import check_labels as oracle
    from overlay import cases


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    labels = Path(__file__).with_name("overlay_labels.csv")
    with TemporaryDirectory() as tmp:
        counts = oracle.verify(args.save or Path(tmp), cases(), labels)
    print(json.dumps(counts, indent=2))


if __name__ == "__main__":
    main()
