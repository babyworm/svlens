"""Verify task inputs with automatic function calls in different argument positions."""

import argparse
import csv
import sys
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bindings.actuals.check_probes import (
    check_order,
    check_return,
)
from bench.cdc_structural.tasks.bindings.actuals.designs import designs, effect_designs
from bench.cdc_structural.tasks.bindings.boundaries.check_labels import (
    Case,
    prove_guards,
)
from bench.cdc_structural.tasks.bindings.boundaries.check_stages import (
    STAGES,
    check_stages,
)
from bench.cdc_structural.tasks.bounded.check_labels import check_sat, replay


def fixtures(filename, sources):
    with (HERE / filename).open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if name not in sources or None in row or None in row.values() or not row["q"]:
                raise ValueError(f"Duplicate or invalid label: {row}")
            rtl = sources.pop(name)
            if bool(row["snapshot"]) != ("snapshot" in rtl):
                raise ValueError(f"Wrong receiver set: {row}")
            values, roles, active = {}, {}, {}
            for dest, prefix in (("q", ""), ("snapshot", "snapshot_")):
                if not row[dest]:
                    continue
                values[dest] = row[dest]
                roles[dest] = {s: row[prefix + s] for s in ("p", "t")}
                if set(roles[dest].values()) - {"data", "control", "absent"}:
                    raise ValueError(f"Invalid role: {row}")
                active[dest] = tuple(s for s, role in roles[dest].items() if role != "absent")
            # Every scored pair in this set must keep its role through opt.
            stages = {stage: {dst: labels.copy() for dst, labels in roles.items()} for stage in STAGES}
            yield Case(
                name=name,
                family=row["family"],
                task="receive",
                rtl=rtl,
                values=values,
                sources=active,
                roles=roles,
                pin_roles=stages["proc"],
                stage_roles=stages,
                second=False,
                limit=None,
                logic=any(v not in ("p_i", "t_i") for v in values.values()),
                split=None,
            )
    if sources:
        raise ValueError(f"Missing labels for {list(sources)}")


def cases(family=None):
    """Only pure function actuals belong in the pair benchmark."""
    for case in fixtures("labels.csv", {name: task.render() for name, task in designs()}):
        if family is None or case.family == family:
            yield case


def controls():
    """Deterministic side effects and explicitly ordered examples, scored separately."""
    yield from fixtures("controls.csv", dict(effect_designs()))


def verify(group, samples, tasks, tmp, sat):
    counts = Counter()
    observed = {}
    for case in samples:
        table = observed[case.name] = replay(case, tmp)
        counts["cases"] += 1
        counts["pairs"] += 2 * len(case.values)
        counts["active"] += sum(map(len, case.sources.values()))
        if sat:
            check_sat(case, table, tmp)
            counts["proofs"] += 4
            if case.name in tasks:
                counts["proofs"] += prove_guards(case, tasks[case.name], table, tmp)
            check_stages(case, table, tmp, counts)
    print(group, dict(counts))
    return observed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sat", action="store_true", help="also verify selector roles and Yosys netlists")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        pure = {c.name: c for c in cases()}
        results = verify("Pure calls", pure.values(), dict(designs()), root, args.sat)
        effects = verify("Effect controls", controls(), {}, root, args.sat)
        check_order(effects, root, args.sat)
        check_return(pure["actual_swap"], results["actual_swap"], root, args.sat)
