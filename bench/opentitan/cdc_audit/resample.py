"""Replay the two blinded samples on the pinned Earlgrey VIOLATION populations."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path

import audit

SEED = "svlens-20261222-fd6d044"
BASE = "5f4723e0b5abd8f90d2cb77546ba512f92f737735d20f9480b489b799a38af9c"
DECLARED = "194d5e71089983bc1d4a0ee7fc5db9a8b04dbfc511afe17fbef8aa48e4bcef87"


def fingerprint(rows):
    # Exclude unstable row IDs, but invalidate reviews for a changed clock or endpoint.
    sites = sorted((*audit.key(r), r["source_domain"], r["dest_domain"], r["rule"], r["relationship"])
                   for r in rows)
    return hashlib.sha256(json.dumps(sites).encode()).hexdigest()


def rank(*parts):
    return hashlib.sha256("\0".join((SEED, *parts)).encode()).digest()


def draws(pairs):
    paths = list(pairs)
    by_source = defaultdict(list)
    for src, dst in paths:
        by_source[src].append(dst)
    sources = sorted(by_source, key=lambda src: rank("source", src))[:40]
    return {
        "path": sorted(paths, key=lambda pair: rank("path", *pair))[:100],
        "source": [(src, min(by_source[src], key=lambda dst: rank("within", src, dst))) for src in sources],
    }


def score(samples, labels, residual):
    by_pair = {audit.key(r): r for r in labels}
    if len(by_pair) != len(labels) or set(by_pair) != set().union(*samples.values()):
        raise ValueError("Provide exactly one review for every distinct sampled pair")
    allowed = {"FP", "TP", "REVIEW", "UNKNOWN"}
    for row in labels:
        if not row["evidence"].strip() or any(row[k] not in allowed for k in ("a", "b", "verdict")):
            raise ValueError(f"Incomplete review for {audit.key(row)}")
    result = {}
    for name, pairs in samples.items():
        rows = [by_pair[p] for p in pairs]
        result[name] = {
            "sources": len({p[0] for p in pairs}),
            "disagreements": sum(r["a"] != r["b"] for r in rows),
            "reviewer_a": Counter(r["a"] for r in rows),
            "reviewer_b": Counter(r["b"] for r in rows),
            "verdicts": Counter(r["verdict"] for r in rows),
            "still_violations": Counter(r["verdict"] for r in rows if audit.key(r) in residual),
        }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("declared", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--blank", action="store_true", help="Only generate a fresh worksheet without judgments")
    args = parser.parse_args()
    before = audit.index(audit.load(args.baseline), "VIOLATION", 2854)
    after = audit.index(audit.load(args.declared), "VIOLATION", 521)
    if fingerprint(before.values()) != BASE or fingerprint(after.values()) != DECLARED:
        raise ValueError("Population changed. Review the RTL again before reusing these judgments.")
    samples = draws(before)
    keys = defaultdict(list)
    for name, pairs in samples.items():
        for i, pair in enumerate(pairs, 1):
            keys[pair].append(f"P{i:03}" if name == "path" else f"S{i:02}")
    args.out.mkdir(parents=True, exist_ok=True)
    audit.write_table(args.out / "worksheet.tsv", [
        dict(draw=",".join(ids), **audit.endpoint(before[pair]), verdict="", evidence="")
        for pair, ids in keys.items()])
    if not args.blank:
        labels = audit.read_table("review-2854.tsv")
        results = score(samples, labels, after)
        if any(row["draw"] != ",".join(keys[audit.key(row)]) for row in labels):
            raise ValueError("Draw IDs do not match the sampled endpoints")
        (args.out / "resample.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
