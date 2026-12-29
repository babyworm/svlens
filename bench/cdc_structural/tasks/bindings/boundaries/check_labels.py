"""Replay task bindings and check where each launch reaches a receiver."""

import argparse
import csv
import sys
import tempfile
from collections import Counter
from dataclasses import dataclass, replace
from itertools import product
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bindings.boundaries.check_stages import (
    STAGES,
    check_stages,
    check_undriven,
)
from bench.cdc_structural.tasks.bindings.check_labels import Case as BindingCase
from bench.cdc_structural.tasks.bindings.check_labels import Task
from bench.cdc_structural.tasks.bounded.check_labels import Case as BoundedCase
from bench.cdc_structural.tasks.bounded.check_labels import check_sat, replay


@dataclass
class Case(BindingCase):
    stage_roles: dict[str, dict[str, dict[str, str]]]


def designs():
    yield "alias_ternary", Task("q <= GUARD ? r : l;", "input logic r, l, sel", "p, p, t", guard="sel")
    yield "alias_after_copy", Task("snapshot <= r; r = l; if (GUARD) q <= r; else q <= l;", guard="r")
    yield (
        "alias_lane",
        Task("a[0] = b[1]; q <= a[0]; snapshot <= b[0];", "input logic [1:0] a, b", "{p,t}, {p,t}"),
    )
    yield "repeated_not", Task("if (GUARD) q <= ~r; else q <= ~r;", guard="l")
    yield "repeated_xor", Task("if (GUARD) q <= r ^ l; else q <= r ^ l;", guard="l")
    yield "binary_identity", Task("if (GUARD) q <= r; else q <= r ^ 1'b0;", guard="l")

    for name, body in (
        ("repeated_not", "if (GUARD) choose = ~r; else choose = ~r;"),
        ("repeated_xor", "choose = GUARD ? (r ^ l) : (r ^ l);"),
    ):
        helper = f"function automatic logic choose(input logic r, l); {body} endfunction"
        yield name + "_inner", Task("q <= choose(r, l);", helper=helper, guard="l")
        yield name + "_actual", Task("q <= r;", "input logic r", "choose(p, t)", helper, guard="l")

    read = "q <= v[1]; snapshot <= v[0];"
    yield "ascending_copy", Task("logic [0:1] v; v = {r,l}; v[1] = v[0]; v[0] = l; " + read)
    yield "overlap_copy", Task("logic [2:0] v; v = {r,l,r}; v[2:1] = v[1:0]; q <= v[2]; snapshot <= v[1];")
    for order, dim in (("down", "[3:0]"), ("up", "[0:3]")):
        def lane(msb, lsb=None, ascending=order == "up"):
            def index(offset):
                return 3 - offset if ascending else offset

            return f"v[{index(msb)}]" if lsb is None else f"v[{index(msb)}:{index(lsb)}]"

        init = f"logic {dim} v; v = {{r,l,r,l}}; "
        yield "shift_" + order, Task(
            init + f"{lane(3, 1)} = {lane(2, 0)}; q <= {lane(3)}; snapshot <= {lane(2)};"
        )
        yield "reverse_" + order, Task(
            init + f"{lane(2, 0)} = {lane(3, 1)}; q <= {lane(2)}; snapshot <= {lane(1)};"
        )
        yield "splice_" + order, Task(
            "logic [2:0] w; " + init + f"{lane(2, 1)} = {{r,l}}; w = {lane(2, 0)}; q <= w[2]; snapshot <= w[0];"
        )
        yield "parts_" + order, Task(
            f"logic {dim} v; logic [3:0] w; {lane(3, 2)} = {{r,l}}; {lane(1, 0)} = {{r,r}}; "
            f"{lane(2, 1)} = {{r,l}}; w = v; q <= w[1]; snapshot <= w[2];"
        )
    for name, initial, write in (
        ("partial_default", "{1'b0,l}", "v[1] = r"),
        ("whole_default", "{1'b0,l}", "v = {r,l}"),
        ("same_lane", "{r,l}", "v[1] = r"),
        ("xor_lane", "{r,l}", "v[1] = r ^ 1'b0"),
    ):
        yield name, Task(f"logic [1:0] v; v = {initial}; if (GUARD) {write}; {read}", guard="l")

    yield "complementary_if", Task("logic v; if (GUARD) v = r; if (!GUARD) v = r; q <= v;", guard="l")
    for keyword in ("case", "casez"):
        yield (
            "binary_" + keyword,
            Task(f"{keyword} (GUARD) 1'b0: q <= r; 1'b1: q <= r; default: q <= 1'b0; endcase", guard="l"),
        )
    high, low = "2'b1?: q <= 1'b1;", "2'b?1: q <= 1'b0;"
    for name, first, last in (("casez_first", high, low), ("casez_reverse", low, high)):
        yield (
            name,
            Task(f"casez (GUARD) {first} {last} default: q <= 1'b0; endcase", guard="{l,r}", selector="tp"),
        )
    for keyword in ("case", "casez"):
        yield (
            keyword + "_key",
            Task(f"{keyword} (1'b1) GUARD: q <= r; default: q <= 1'b0; endcase", guard="l"),
        )
    for name, keyword, pattern in (
        ("case_multi", "case", "2'b01, 2'b10"),
        ("casez_high", "casez", "2'b1?"),
        ("casez_low", "casez", "2'b?1"),
        ("casez_both", "casez", "2'b11"),
    ):
        yield (
            name,
            Task(f"{keyword} (GUARD) {pattern}: q <= 1'b1; default: q <= 1'b0; endcase",
                 guard="{l,r}", selector="tp"),
        )


def cases(family=None):
    tasks = dict(designs())
    overrides = {}
    with (HERE / "stages.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            key = row["name"], row["dest"], row["source"]
            if key in overrides or None in row or None in row.values():
                raise ValueError(f"Invalid stage label: {row}")
            overrides[key] = row
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if name not in tasks or None in row or None in row.values():
                raise ValueError(f"Invalid binding: {row}")
            task = tasks.pop(name)
            if bool(row["snapshot"]) != ("snapshot" in task.body):
                raise ValueError(f"Wrong receiver set: {row}")
            values, roles, sources = {}, {}, {}
            stages = {key: {} for key in STAGES}
            for dest, prefix in (("q", ""), ("snapshot", "snapshot_")):
                if not row[dest]:
                    continue
                values[dest] = row[dest]
                roles[dest] = {s: row[prefix + s] for s in ("p", "t")}
                sources[dest] = tuple(s for s, role in roles[dest].items() if role != "absent")
                for src, role in roles[dest].items():
                    if role not in ("data", "control", "absent") or (
                        role == "control" and not (task.guard and src in task.selector)
                    ):
                        raise ValueError(f"Invalid settled role: {row}")
                    override = overrides.pop((name, dest, src), {})
                    for stage, labels in stages.items():
                        pin = override.get(stage, role)
                        if pin not in ("data", "control", "both", "absent"):
                            raise ValueError(f"Invalid pin role: {override}")
                        labels.setdefault(dest, {})[src] = pin
            if family is None or row["family"] == family:
                yield Case(
                    name=name,
                    family=row["family"],
                    task="receive",
                    rtl=task.render(),
                    values=values,
                    sources=sources,
                    roles=roles,
                    pin_roles=stages["proc"],
                    stage_roles=stages,
                    limit=None,
                    second=False,
                    logic=any(v not in ("p_i", "t_i") for v in values.values()),
                    split=None,
                )
    if tasks or overrides:
        raise ValueError(f"Missing tasks {list(tasks)}, unbound pin labels {list(overrides)}")


def undriven():
    """This fixture has an invalid receiver input. Keep it out of pair scoring."""
    return BoundedCase(
        name="undriven_high",
        task="receive",
        rtl=Task("logic [1:0] v; v[0] = l; q <= v[1]; snapshot <= v[0];").render(),
        values={"q": "1'bx", "snapshot": "t_i"},
        sources={"q": (), "snapshot": ("t",)},
        roles={},
        limit=None,
        second=False,
        logic=False,
    )


def prove_guards(case, task, observed, tmp):
    if not task.guard:
        return 0
    # Replace only reads in selectors. A data occurrence of the same
    # launch (e.g. the low bit of a whole-vector write) stays live.
    for bits in product("01", repeat=len(task.selector)):
        fixed = dict(zip(task.selector, bits, strict=True))
        literal = f"{len(bits)}'b{''.join(bits)}"
        forced = replace(case, rtl=replace(task, guard=literal).render())
        table = {f"{i:02b}": "" for i in range(4)}
        for state in table:
            for offset, labels in enumerate(case.roles.values()):
                index = "".join(
                    fixed[s] if labels[s] == "control" else v for s, v in zip("pt", state, strict=True)
                )
                table[state] += observed[index][offset]
        check_sat(forced, table, tmp)
    return 4 * (1 << len(task.selector))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sat", action="store_true", help="also verify selector roles and Yosys netlists")
    args = parser.parse_args()
    tasks = dict(designs())
    totals = Counter()
    with tempfile.TemporaryDirectory() as work:
        tmp = Path(work)
        for case in cases():
            observed = replay(case, tmp)
            totals["cases"] += 1
            totals["pairs"] += 2 * len(case.values)
            if args.sat:
                check_sat(case, observed, tmp)
                totals["proofs"] += 4 + prove_guards(case, tasks[case.name], observed, tmp)
                check_stages(case, observed, tmp, totals)
        bad_lane = undriven()
        replay(bad_lane, tmp)
        if args.sat:
            check_undriven(bad_lane, tmp)
            totals["undriven"] += 1
    print(dict(totals))
