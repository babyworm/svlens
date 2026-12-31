"""Replay reported arrival probes against sampled RTL and split first-load tables."""

import argparse
import json
import re
import sys
from collections import Counter
from itertools import permutations
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[7]))
from bench.cdc_structural.score.score import analyze
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.arrivals.check_arrivals import (
    BINARY,
    STAGES,
)
from bench.cdc_structural.tasks.bindings.branch_effects.correlated.score import fixtures


def evaluate(expression, bits):
    # The published examples use simple top names and one-bit operators.
    tokens = iter(re.findall(r"top\.\w+|@[1-4]|\S", expression))

    def read():
        op = next(tokens)
        if op == "~":
            return 1 - read()
        if op != "(":
            return bits[op]
        left, op, right = read(), next(tokens), read()
        if op == "?" and next(tokens) == ":":
            other = read()
            value = right if left else other
        elif op == "&":
            value = left & right
        elif op == "^":
            value = left ^ right
        else:
            raise ValueError(f"Unknown operator {op}")
        if next(tokens) != ")":
            raise ValueError("Malformed expression")
        return value

    try:
        value = read()
    except (StopIteration, KeyError) as exc:
        raise ValueError("Incomplete expression or missing input") from exc
    if next(tokens, None):
        raise ValueError("Trailing expression")
    return value


def replay(case, source, a):
    order = a["order"]
    role = "trigger" if source == "p" else "condition"
    pins = {f"@{i}" for i in order}
    if (a["role"] != role or a["trigger"] != "top.p" or a["source_bit"] != f"top.{source}"
            or a["dest_bit"] != "top.snapshot" or not 2 <= len(order) <= 4
            or sorted(order) != list(range(1, len(order) + 1))
            or pins != set(re.findall(r"@\d+", a["expression"]))):
        raise ValueError("Wrong probe endpoint, role or pin order")
    levels = {i["signal"].removeprefix("top."): i["value"] for i in a["fixed_inputs"]}
    if (len(levels) != len(a["fixed_inputs"]) or "p" in levels or levels.keys() - set(case.sources)
            or set(levels.values()) - {0, 1} or (role == "condition" and source not in levels)):
        raise ValueError("Invalid fixed inputs")

    def value(fixed, copies):
        data = {f"top.{k}": v for k, v in fixed.items()}
        return evaluate(a["expression"], {"0": 0, "1": 1, **data, **copies})

    for launch in BINARY:
        fixed = dict(zip(case.sources, map(int, launch), strict=True))
        trigger = fixed.pop("p")
        if value(fixed, dict.fromkeys(pins, trigger)) != int(case.expected(*launch)[1]):
            raise ValueError("Wrong settled D")

    def path(fixed):
        copies = dict.fromkeys(pins, 0)
        values = str(value(fixed, copies))
        for pin in order:
            copies[f"@{pin}"] = 1
            values += str(value(fixed, copies))
        return values

    d = path(levels)
    if d != a["d"] or d[0] != d[-1] or len(set(d)) != 2:
        raise ValueError("Order does not reproduce the reported pulse")
    if role == "condition":
        flipped = path({**levels, source: 1 - levels[source]})
        if flipped != a.get("flipped_d") or flipped != len(d) * d[0]:
            raise ValueError("Flipping the condition fails to suppress the pulse")
    elif "flipped_d" in a:
        raise ValueError("A trigger cannot be a fixed input")
    return levels


def match(a, levels, ref):
    """Find a stage-local order with identical states, including the flip."""
    loads = [s for _, s in ref["cuts"]]
    pins = [i for i, s in enumerate(loads) if s == "p"]
    if len(pins) != len(a["order"]) or set(loads) - {"p"} - levels.keys():
        return None
    start = sum(1 << i for i, s in enumerate(loads) if levels.get(s))
    flip = sum(1 << i for i, s in enumerate(loads) if f"top.{s}" == a["source_bit"])
    for order in permutations(pins):
        states = [start]
        for i in order:
            states.append(states[-1] | (1 << i))
        if "".join(str(ref["table"][k]) for k in states) != a["d"]:
            continue
        if "flipped_d" in a and "".join(str(ref["table"][k ^ flip]) for k in states) != a["flipped_d"]:
            continue
        return order
    return None


def score(binary, reference, options):
    totals = Counter()
    evidence = {}
    for case in fixtures():
        rows, _ = analyze(binary, case.rtl, ["--network-json", *options], graph=True)
        for row in rows:
            source = row["source"].removeprefix("top.")
            hold = row.get("hold_check", {})
            probe = hold.get("arrival_probe")
            if row["dest"] != "top.snapshot" or case.pin_roles["snapshot"].get(source) != "absent":
                if probe:
                    raise ValueError(f"{case.name}: unexpected probe on {source}")
                continue
            key = f"{case.name}/{source}"
            if key in evidence:
                raise ValueError(f"Duplicate finding for {key}")
            evidence[key] = {"category": row["category"]}
            if row["category"] == "INFO":
                totals["info"] += 1
                continue
            if not probe:
                totals["missing_probe"] += 1
                continue
            if (not hold.get("settled_data_independent") or hold["status"] != "unproven"
                    or hold.get("trace") or hold.get("vcd")):
                raise ValueError(f"{key}: mixed logical and temporal evidence")
            levels = replay(case, source, probe)
            totals[probe["role"]] += 1
            record = evidence[key]
            record["probe"] = probe
            for stage in STAGES:
                ref = json.loads((reference / case.name / stage / "arrivals.json").read_text())
                label = source in ref[probe["role"]]
                order = match(probe, levels, ref)
                record[stage] = {"role_observed": label, "matching_order": order}
                if label:
                    totals[stage + "_role"] += 1
                if order is not None:
                    totals[stage + "_replay"] += 1
    return {"totals": totals, "evidence": evidence}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("reference", type=Path, help="Output of check_arrivals.py --save")
    parser.add_argument("--save", type=Path)
    parser.add_argument("--extended-checks", action="store_true")
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()
    result = score(args.binary.resolve(), args.reference, ["--extended-checks"] if args.extended_checks else [])
    print(json.dumps(result["totals"], sort_keys=True))
    if args.save:
        args.save.write_text(json.dumps(result, indent=2) + "\n")
    counts = result["totals"]
    seen = counts["trigger"] + counts["condition"]
    if args.strict and (not seen or counts["missing_probe"] or counts["proc_replay"] != seen):
        raise SystemExit("Expected a proc replay for every reported warning with no settled dependency")
