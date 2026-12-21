"""Replay the fixed OpenTitan sample and build per-crossing review queues."""
import argparse
import csv
import hashlib
import json
import re
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
JOIN = re.compile(
    r"Independent synchronizers (\S+) \(.*?\) and (\S+) \(.*?\) share "
    r"join=(\S+) op=(\S+) roles=(\S+) depths=(\d+),(\d+)"
)


def key(row):
    return row["source"], row["dest"]


def rank(row):
    return hashlib.sha256(("\0".join(("svlens-20261221", *key(row)))).encode()).digest()


def read_table(name):
    with (HERE / name).open() as stream:
        return list(csv.DictReader(stream, delimiter="\t"))


def write_table(path, rows):
    with path.open("w") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]), delimiter="\t", lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def load(path):
    with path.open() as stream:
        rows = json.load(stream)["crossings"]
    return [x for x in rows if x["category"] in ("VIOLATION", "CAUTION")]


def index(rows, category, expected):
    subset = [x for x in rows if x["category"] == category]
    by_pair = {key(x): x for x in subset}
    if len(subset) != expected or len(by_pair) != expected:
        raise ValueError(f"Expected {expected} distinct {category} pairs. Recheck the input revision.")
    return by_pair


def endpoint(x):
    return {k: x[k] for k in ("id", "source", "dest", "source_domain", "dest_domain", "relationship", "rule")}


def review(x, added):
    match = JOIN.search(x["rationale"])
    if not match or x["rule"] != "Ac_cdc03":
        raise ValueError(f"Recheck join evidence on {x['id']}")
    first, second, join, op, roles, a, b = match.groups()
    incomplete = "Incomplete reconvergence" in x["rationale"]
    if added and "flash_rma_ack." in first:
        task = "Check RMA and KMAC ack ordering and independent reset release at the request FSM."
    elif added:
        if ".u_aon_timer_aon.u_tlul_fifo.rspfifo." not in first or ".fifo_wptr_q[" not in join:
            raise ValueError("Unexpected added pointer path")
        task = "Trace TL response backpressure to write enable. Check wvalid while full and reset release."
    elif join.endswith(".src_level[0]") and op == "^":
        task = "Check ADC configuration stability through event generation and spacing between toggles."
    elif "fifo_" in join.rsplit(".", 1)[-1]:
        task = "Check FIFO transfer qualification, empty/full flags and independent resets."
    elif "data" in roles:
        task = "Prove data hold time across the select transition and check coherent capture."
    else:
        task = "Check whether synchronized controls can arrive on different cycles at this state update."
    return dict(endpoint(x), added=added, role=(x["fifo_structure"] or {}).get("role", "ack"),
                first=first, second=second, join=join, operation=op, roles=roles, depth_a=a, depth_b=b,
                incomplete=incomplete, review=("Resolve bit mapping first. " if incomplete else "") + task)


def clock_pair(x):
    return x["source_domain"], x["dest_domain"]


def read_phases(path, divided):
    if path is None:
        return {}
    known = set(map(clock_pair, divided))
    phases = {}
    with path.open() as stream:
        rows = csv.DictReader(stream, delimiter="\t")
        if rows.fieldnames != ["source_domain", "dest_domain", "offset_ps", "reason"]:
            raise ValueError("Expected source_domain, dest_domain, offset_ps and reason columns")
        for row in rows:
            pair = clock_pair(row)
            if pair not in known or pair in phases:
                raise ValueError(f"Unknown or duplicate divided clock pair {pair}")
            if None in row or not (row["reason"] or "").strip() or not re.fullmatch(r"[+-]?[0-9]+", row["offset_ps"] or ""):
                raise ValueError(f"Provide a signed integer offset in ps and a reason for {pair}")
            phases[pair] = (int(row["offset_ps"]), row["reason"].strip())
    return phases


def timing(x, phases) -> dict:
    offset, reason = phases.get(clock_pair(x), (None, ""))
    setup = x["sdc_multicycle_setup_cycles"]
    hold = x["sdc_multicycle_hold_cycles"]
    if x["sdc_multicycle_ambiguous"]:
        action = "Resolve conflicting multicycle constraints"
    elif (setup is None) != (hold is None):
        action = "Review unpaired setup/hold exception and default edge choice"
    elif setup is not None:
        action = "Verify exception scope and launch/capture edges in STA"
    elif offset is not None:
        action = "Compare the declared phase against STA waveforms and verify both timing checks"
    else:
        action = "Check waveform, phase, enable alignment and both timing checks in STA"
    return dict(endpoint(x), offset_ps=offset, phase_reason=reason, setup=setup, hold=hold,
                start=x["sdc_multicycle_start_referenced"],
                false_path=x["sdc_false_path"], review=action)


def templates(out, rows):
    candidates = Counter(x["source"] for x in rows if "quasi-static" in x["recommendation"]
                         and not set("*?").intersection(x["source"]))
    with (out / "candidates.yaml.txt").open("w") as stream:
        print("# Copy only reviewed entries. A source declaration affects every matching receiver.", file=stream)
        print("# declarations:", file=stream)
        for n, (signal, count) in enumerate(sorted(candidates.items()), 1):
            print(f"#   - id: REVIEW-{n:04}  # {count} violation(s)\n#     kind: quasi-static\n"
                  f"#     signal: {json.dumps(signal)}\n#     reason: \"\"", file=stream)
    return len(candidates)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("declared", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--phases", type=Path, help="Review-only clock pair offsets in a TSV file")
    args = parser.parse_args()
    out = args.output
    out.mkdir(exist_ok=True, parents=True)
    base, declared = load(args.baseline), load(args.declared)
    violations = index(base, "VIOLATION", 3132)
    cautions = index(base, "CAUTION", 2187)
    residual = index(declared, "VIOLATION", 540)
    kept = index(declared, "CAUTION", 2049)
    if not (residual.keys() <= violations.keys() and kept.keys() <= cautions.keys()):
        raise ValueError("The declared report introduces new pairs")
    sample = read_table("sample.tsv")
    if [key(x) for x in sample] != sorted(violations, key=lambda pair: rank(violations[pair]))[:100]:
        raise ValueError("The original sample no longer matches. Re-adjudicate changed paths.")
    if any(x["rule"] != "Ac_cdc01" or x["relationship"] != "asynchronous" for x in violations.values()):
        raise ValueError("The population changed")
    added = set(map(key, read_table("added.tsv")))
    if len(added) != 12 or not added <= cautions.keys():
        raise ValueError("Check the reconvergence control run")
    joins = [review(x, k in added) for k, x in cautions.items()
             if k in added or (x["fifo_structure"] or {}).get("role") in ("read_pointer", "write_pointer")]
    if len(joins) != 93:
        raise ValueError("Pointer population changed")
    divided = [x for x in cautions.values() if x["relationship"] == "divided"]
    phases = read_phases(args.phases, divided)
    write_table(out / "joins.tsv", joins)
    write_table(out / "timing.tsv", [timing(x, phases) for x in divided])
    write_table(out / "residual.tsv", [
        dict(endpoint(x), source_ip=x["source"].split(".")[1], dest_ip=x["dest"].split(".")[1],
             hints=" ".join(tag for tag in ("Ac_cdc02", "Ac_cdc08", "Ac_cdc11") if tag in x["recommendation"]))
        for x in residual.values()])
    summary = {
        "sample": Counter(x["verdict"] for x in sample),
        "sample_still_violations": Counter(x["verdict"] for x in sample if key(x) in residual),
        "residual_by_source": Counter(x["source"].split(".")[1] for x in residual.values()),
        "residual_by_destination": Counter(x["dest"].split(".")[1] for x in residual.values()),
        "residual_sources": len({x["source"] for x in residual.values()}),
        "cautions": Counter(x["relationship"] for x in cautions.values()),
        "cautions_after": Counter(x["relationship"] for x in kept.values()),
        "join_roles": Counter(x["role"] for x in joins),
        "incomplete_joins": sum(1 for x in joins if x["incomplete"]),
        "disabled_templates": templates(out, violations.values()),
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")


if __name__ == "__main__":
    main()
