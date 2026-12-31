"""Check post-reset regression labels in the after column of a strict hold_diff CSV.

Run hold_diff.py --require-same-pairs --csv before this check. The four
benchmarks cover conditional retention, direct captures and reset exclusions.
The SPI sample was selected from a report. This is not a defect recall or
signoff metric.
"""

import argparse
import csv
import json
import sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
GATEWAY = "top_earlgrey.u_rv_plic.u_gateway."
# Keep the denominator pinned even if an input report omits an entire family.
GROUPS = {
    "irq.ia": (114, "reset_invariant", ""),
    "irq.ip_o": (114, "reset_invariant", ""),
    "irq.src_q": (114, "direct", ""),
    "spi.both": (25, "no_path", ""),
    "spi.dest": (5, "no_path", ""),
    "spi.source": (17, "reset_held", ""),
    "spi.neither": (32, "!=reset_held", ""),
    "usb": (72, "receiver_invariant or reset_invariant", "VIOLATION"),
    "sysrst": (33, "reset_invariant", "VIOLATION"),
}


def read(path):
    with path.open(newline="") as stream:
        yield from csv.DictReader(stream)


def reference():
    pairs = {}

    def add(group, source, dest):
        if (source, dest) in pairs:
            raise ValueError(f"Duplicate reference pair {source} -> {dest}")
        pairs[source, dest] = group

    for r in read(HERE / "hold_irq_reset/expected.csv"):
        if r["base"] != "proven" or r["step"] != "proven":
            raise ValueError(f"Missing IRQ proof for {r['source']}")
        for end in ("ia", "ip_o", "src_q"):
            add("irq." + end, r["source"], GATEWAY + end)
    for r in read(HERE / "hold_spi_reset/cases.csv"):
        add("spi." + r["expected"], r["source"], r["dest"])
    for r in read(HERE / "hold_usb_receiver/cases.csv"):
        # Select from an independent miter, including paths missed by a report.
        if r["free_start"] == "sensitive":
            if r["from_reset"] != "receiver_zero":
                raise ValueError(f"Missing receiver proof for {r['dest']}")
            add("usb", r["source"], r["dest"])
    for r in read(HERE / "hold_sysrst_fifo/expected.csv"):
        if r["reset_no_write"] != "held":
            raise ValueError(f"Missing FIFO proof for {r['source']}")
        add("sysrst", r["source"], r["dest"])
    counts = Counter(pairs.values())
    if counts != {name: count for name, (count, _, _) in GROUPS.items()}:
        raise ValueError(f"Unexpected reference population {counts}")
    return pairs


def compare(pairs, rows):
    found = defaultdict(list)
    for row in rows:
        key = row["source"], row["dest"]
        if key in pairs:
            found[key].append((row["after"], row["after_category"]))
    for (source, dest), group in pairs.items():
        _, expected, category = GROUPS[group]
        observed = found[source, dest]
        after = "|".join(kind for kind, _ in observed)
        actual_category = "|".join(value for _, value in observed)
        if len(observed) > 1 or after == "ambiguous":
            result = "duplicate"
        elif after in {"", "missing", "no_check"}:
            result = "missing"
        elif category and actual_category != category:
            result = "mismatch"
        elif group == "usb":
            # Either endpoint can retain its reset value. The crossing stays live.
            result = "match" if after in {"receiver_invariant", "reset_invariant"} else "mismatch"
        elif group == "spi.neither":
            # Other proofs can succeed even when CSB holds neither endpoint.
            result = "mismatch" if after == "reset_held" else "match"
        else:
            result = "match" if after == expected else "mismatch"
        yield {
            "group": group,
            "source": source,
            "dest": dest,
            "expected": expected,
            "expected_category": category,
            "after": after,
            "after_category": actual_category,
            "result": result,
        }


def usb_sensitivity(crossings):
    """Compare raw structural coverage, including rows without a hold result."""
    labels = {}
    for row in read(HERE / "hold_usb_receiver/cases.csv"):
        key = row["source"], row["dest"]
        if key in labels or row["free_start"] not in {"sensitive", "independent"}:
            raise ValueError(f"Invalid USB miter label for {key}")
        labels[key] = row["free_start"] == "sensitive"
    if len(labels) != 108 or sum(labels.values()) != 72:
        raise ValueError("Unexpected USB miter population")
    observed = set()
    for row in crossings:
        key = row["source"], row["dest"]
        if key in labels:
            observed.add(key)
    result = {"tp": 0, "tn": 0, "fp": 0, "fn": 0}
    for key, expected in labels.items():
        if key in observed:
            result["tp" if expected else "fp"] += 1
        else:
            result["fn" if expected else "tn"] += 1
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("diff", type=Path, help="CSV from hold_diff.py --require-same-pairs")
    parser.add_argument("--csv", type=Path, help="write one result per reference pair")
    parser.add_argument("--usb-report", type=Path, help="check all 108 USB miter pairs against raw CDC JSON")
    args = parser.parse_args(argv)
    rows = list(compare(reference(), read(args.diff)))
    if args.csv:
        with args.csv.open("w", newline="") as stream:
            writer = csv.DictWriter(stream, list(rows[0]), lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
    for group in GROUPS:
        sample = [r for r in rows if r["group"] == group]
        matches = sum(r["result"] == "match" for r in sample)
        kinds = Counter(r["after"] or "missing" for r in sample)
        print(group, f"{matches}/{len(sample)}", dict(sorted(kinds.items())))
    counts = Counter(r["result"] for r in rows)
    print("post-reset regression", dict(sorted(counts.items())))
    for r in rows:
        if r["result"] != "match":
            print(
                f"{r['result']} {r['source']} -> {r['dest']} "
                f"expected {r['expected']} {r['expected_category']} "
                f"got {r['after']} {r['after_category']}",
                file=sys.stderr,
            )
    failed = counts["match"] != len(rows)
    if args.usb_report:
        with args.usb_report.open() as stream:
            raw = usb_sensitivity(json.load(stream)["crossings"])
        print("USB free-start data sensitivity", raw)
        failed |= bool(raw["fp"] or raw["fn"])
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
