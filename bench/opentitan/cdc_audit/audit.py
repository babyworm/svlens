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
        report = json.load(stream)
    rows = [x for x in report["crossings"] if x["category"] in ("VIOLATION", "CAUTION")]
    if report.get("version") in ("1.6", "1.7", "1.8"):
        check_clock_pairs(divided_cautions(rows), report.get("divided_clock_pairs"))
    elif report.get("version") not in ("1.4", "1.5"):
        raise ValueError(f"Unsupported CDC report version in {path}")
    return rows


def population(before_v, before_c, after_v, after_c):
    # The two report files must come from the same revision of the checker.
    counts = before_v, before_c, after_v, after_c
    if counts == (2729, 1616, 520, 1477):
        return "masked"
    if counts == (2735, 1616, 520, 1477):
        return "folded"
    if counts == (2736, 1616, 521, 1477):
        return "selects"
    if counts == (2854, 1614, 521, 1477):
        return "lanes"
    if counts == (2860, 1614, 521, 1477):
        return "current"
    if counts == (3078, 1614, 524, 1477):
        return "before_projection"
    if counts == (3108, 1615, 540, 1477):
        return "before_filter"
    if counts == (3132, 2187, 540, 2049):
        return "original"
    raise ValueError(f"Unknown or mixed audit populations {counts}. Recheck the input revision.")


def reviewed_sample(profile):
    rows = read_table("sample.tsv")
    if profile == "masked":
        return rows
    # Each reduction filled the last ranks with the next eligible pairs.
    # Restore retired rows in reverse order to replay the older samples.
    rows = sorted(rows[:-1] + read_table("retired_masked.tsv"), key=rank)
    if profile in ("folded", "selects"):
        return rows
    # The 24 USB paths that `selects` leaves out as well were not in the sample.
    retired = read_table("retired_selects.tsv")
    rows = sorted(rows[:-len(retired)] + retired, key=rank)
    if profile in ("lanes", "current"):
        return rows
    retired = read_table("retired_projection.tsv")
    rows = sorted(rows[:-len(retired)] + retired, key=rank)
    if profile == "before_projection":
        return rows
    return sorted(rows[:-1] + read_table("retired.tsv"), key=rank)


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


CLOCK_FIELDS = ("source_domain", "dest_domain", "source_edge", "dest_edge")


def clock_key(x):
    return tuple(x.get(k, "") for k in CLOCK_FIELDS)


def divided_cautions(rows):
    return [x for x in rows if x["category"] == "CAUTION" and x["relationship"] == "divided"]


def checked_divided(base, declared):
    # Row IDs may change when signal declarations lower unrelated findings.
    def evidence(rows):
        return {key(x): (x["rule"], clock_key(x), x.get("clock_phase")) for x in rows}

    divided = divided_cautions(base)
    if evidence(divided) != evidence(divided_cautions(declared)):
        raise ValueError("Divided crossings, clock edges or native phases differ between reports")
    return divided


def check_clock_pairs(divided, pairs):
    phases = read_phases(None, divided, require_edges=True)
    counts = Counter(map(clock_key, divided))
    if not isinstance(pairs, list) or len(pairs) != len(counts):
        raise ValueError("Missing or inconsistent divided_clock_pairs")
    for pair in pairs:
        if not isinstance(pair, dict):
            raise ValueError("Expected an object in divided_clock_pairs")
        group = clock_key(pair)
        if (type(pair.get("cautions")) is not int or pair["cautions"] != counts.pop(group, None) or
                "phase_id" not in pair or pair["phase_id"] != (phases[group] or {}).get("id")):
            raise ValueError(f"Divided clock counts or phase ID disagree with crossings for {group}")


def read_phases(path, divided, require_edges=False):
    known, phases, ids = {}, {}, {}
    for x in divided:
        group = clock_key(x)
        native = x.get("clock_phase")
        if any(not isinstance(domain, str) or not domain.strip() for domain in group[:2]):
            raise ValueError(f"Invalid divided clock domains {group}")
        if require_edges or native is not None or "source_edge" in x or "dest_edge" in x:
            if any(edge not in ("posedge", "negedge") for edge in group[2:]):
                raise ValueError(f"Invalid divided clock edges {group}")
        known.setdefault(group[:2], set()).add(group)
        if native is not None:
            if (not isinstance(native, dict) or clock_key(native) != group or type(native.get("offset_ps")) is not int or
                    not native.get("id") or not (native.get("reason") or "").strip()):
                raise ValueError(f"Invalid native clock phase for {group}")
            if ids.setdefault(native["id"], group) != group:
                raise ValueError(f"Duplicate clock phase id {native['id']}")
        if phases.setdefault(group, native) != native:
            raise ValueError(f"Inconsistent native clock phases for {group}")
    if path is None:
        return phases
    with path.open() as stream:
        rows = csv.DictReader(stream, delimiter="\t")
        if rows.fieldnames != ["source_domain", "dest_domain", "offset_ps", "reason"]:
            raise ValueError("Expected source_domain, dest_domain, offset_ps and reason columns")
        for row in rows:
            pair = clock_key(row)[:2]
            if pair not in known or len(known[pair]) != 1:
                raise ValueError(f"Unknown or ambiguous divided clock pair {pair}")
            group, = known[pair]
            if phases[group] is not None:
                raise ValueError(f"Duplicate divided clock phase for {group}")
            if None in row or not (row["reason"] or "").strip() or not re.fullmatch(r"[+-]?[0-9]+", row["offset_ps"] or ""):
                raise ValueError(f"Provide a signed integer offset in ps and a reason for {pair}")
            phases[group] = dict(offset_ps=int(row["offset_ps"]), reason=row["reason"].strip())
    return phases


def timing(x, phases) -> dict:
    phase = phases.get(clock_key(x)) or {}
    offset = phase.get("offset_ps")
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
    return dict(endpoint(x), source_edge=x.get("source_edge"), dest_edge=x.get("dest_edge"),
                offset_ps=offset, phase_reason=phase.get("reason", ""), phase_id=phase.get("id"),
                phase_owner=phase.get("owner"), phase_date=phase.get("date"), setup=setup, hold=hold,
                setup_reference=x.get("sdc_multicycle_setup_reference"),
                hold_reference=x.get("sdc_multicycle_hold_reference"),
                timing_review=" | ".join(x.get("timing_review") or []),
                start=x.get("sdc_multicycle_start_referenced"),
                false_path=x["sdc_false_path"], review=action)


def clock_templates(out, rows):
    groups = Counter(map(clock_key, rows))
    declared = {clock_key(x): x["clock_phase"]["id"] for x in rows if x.get("clock_phase")}
    with (out / "clock-phases.yaml.txt").open("w") as stream:
        print("# Verify both edges, waveform and mode before completing any entry.", file=stream)
        print("# declarations:", file=stream)
        for n, (group, count) in enumerate(sorted(groups.items(), key=lambda item: (-item[1], item[0])), 1):
            if group in declared:
                print(f"#   # {count} CAUTION rows for {json.dumps(group)} already have "
                      f"phase {json.dumps(declared[group])}", file=stream)
                continue
            print(f"#   - id: CLOCK-REVIEW-{n:04}  # {count} CAUTION rows\n#     kind: divided-clock", file=stream)
            for field, value in zip(CLOCK_FIELDS, group):
                print(f"#     {field}: {json.dumps(value)}", file=stream)
            print('#     offset_ps:  # signed integer ps\n#     reason: ""\n#     owner: ""\n#     date: ""', file=stream)
    return len(groups) - len(declared)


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
    before = Counter(x["category"] for x in base)
    after = Counter(x["category"] for x in declared)
    profile = population(before["VIOLATION"], before["CAUTION"], after["VIOLATION"], after["CAUTION"])
    violations = index(base, "VIOLATION", before["VIOLATION"])
    cautions = index(base, "CAUTION", before["CAUTION"])
    residual = index(declared, "VIOLATION", after["VIOLATION"])
    kept = index(declared, "CAUTION", after["CAUTION"])
    if not (residual.keys() <= violations.keys() and kept.keys() <= cautions.keys()):
        raise ValueError("The declared report introduces new pairs")
    sample = reviewed_sample(profile)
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
    divided = checked_divided(base, declared)
    phases = read_phases(args.phases, divided)
    write_table(out / "joins.tsv", joins)
    write_table(out / "timing.tsv", [timing(x, phases) for x in divided])
    write_table(out / "residual.tsv", [
        dict(endpoint(x), source_ip=x["source"].split(".")[1], dest_ip=x["dest"].split(".")[1],
             hints=" ".join(tag for tag in ("Ac_cdc02", "Ac_cdc08", "Ac_cdc11") if tag in x["recommendation"]))
        for x in residual.values()])
    summary = {
        "population": profile,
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
        "clock_groups": len(phases),
        "disabled_clock_templates": clock_templates(out, divided),
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")


if __name__ == "__main__":
    main()
