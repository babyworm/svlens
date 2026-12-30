"""Check effective constants at the store and lane reachability independently."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .check_dynamic_index import verify_cases
    from .constant_index import cases
else:
    from check_dynamic_index import verify_cases
    from constant_index import cases


def verify(out):
    labels = Path(__file__).with_name("constant_index_labels.csv")
    report = verify_cases(out, cases(), labels, raw_address=False)
    counts = report["checked"]
    counts["equivalent_rtl_vectors"] = 0
    # These distinct selector updates all store to {0, a0}.
    for observed in (1, 3):
        reference = out / f"constant_index_low_half_r{observed}" / "top.txt"
        for variant in ("fixed_high", "fixed_chain"):
            peer = out / f"constant_index_{variant}_r{observed}" / "top.txt"
            if reference.read_bytes() != peer.read_bytes():
                raise ValueError(f"RTL captures disagree between {reference} and {peer}")
            counts["equivalent_rtl_vectors"] += len(reference.read_bytes().splitlines())
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, netlists and proof logs")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        report = verify(args.save or Path(tmp))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
