"""Compare the pinned CSR-idle hold diff with independent source labels."""

import argparse
import csv
from collections import Counter
from pathlib import Path


def check(labels, pairs):
    counts = Counter()
    unseen = set(labels)
    seen = set()
    for row in pairs:
        source = row["source"]
        if source not in labels or row["before"] != "unproven":
            continue
        pair = source, row["dest"]
        if pair in seen:
            raise ValueError(f"Duplicate pair {pair}")
        seen.add(pair)
        unseen.discard(source)
        expected = labels[source]
        if expected not in ("held", "open"):
            raise ValueError(f"No integrated reference for {source}")
        # An open source admits a change. That alone cannot prove a bad capture.
        want = "source_invariant" if expected == "held" else "unproven"
        if row["after"] != want:
            raise ValueError(f"{pair} expected {want}, observed {row['after']}")
        if any(row["before_" + k] != row["after_" + k] for k in ("category", "rule")):
            raise ValueError(f"Structural finding changed for {pair}")
        counts[expected] += 1
    return counts, unseen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("diff", type=Path, help="strict hold_diff CSV from declarations to CSR idle")
    parser.add_argument("csr", type=Path, help="csr_idle.csv from idle.py")
    parser.add_argument("otp", type=Path, help="otp_idle.csv from hold_otp_idle/otp_idle.py")
    args = parser.parse_args()
    with args.diff.open() as stream:
        pairs = list(csv.DictReader(stream))
    with args.csr.open() as stream:
        banks = list(csv.DictReader(stream))
    with args.otp.open() as stream:
        storage = [r for r in csv.DictReader(stream) if r["property"] == "next equals current"]
    if len(banks) != 597 or len(storage) != 2 or len(pairs) != 2799:
        parser.error("Unexpected pinned Earlgrey population")
    if any(r["result"] != "proven" or r["state_raw_q"] != "100110101000" or r["rst_ni"] != "1"
           for r in storage):
        parser.error("Missing HW_CFG IdleSt proof")
    for ip, expected in (("spi_device", (483, 15, 10)), ("usbdev", (279, 1, 125)), ("otp", (202, 0, 0))):
        labels = {r["source"]: r["integrated"] for r in banks if r["ip"] == ip}
        if ip == "otp":
            labels = {r["signal"]: "held" for r in storage}
        counts, unseen = check(labels, pairs)
        actual = counts["held"], counts["open"], len(unseen)
        if actual != expected:
            parser.error(f"{ip} expected {expected}, observed {actual}")
        print(ip, "held pairs", actual[0], "open pairs", actual[1], "banks outside comparison", actual[2])


if __name__ == "__main__":
    main()
