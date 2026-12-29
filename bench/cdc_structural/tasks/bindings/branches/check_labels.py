"""Check automatic function branches and adjacent task-local writes."""

import argparse
import sys
import tempfile
from collections import Counter
from dataclasses import dataclass, replace
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bindings.actuals.check_labels import fixtures
from bench.cdc_structural.tasks.bindings.boundaries import check_labels as boundaries
from bench.cdc_structural.tasks.bindings.boundaries.check_stages import (
    STAGES,
    check_stages,
)
from bench.cdc_structural.tasks.bindings.check_labels import Task
from bench.cdc_structural.tasks.bounded.check_labels import check_sat, replay


def designs():
    def choose(yes="~r", no="r", test="GUARD"):
        return (
            "function automatic logic choose(input logic r, l);\n"
            f"        if ({test}) choose = {yes}; else choose = {no};\n"
            "    endfunction"
        )

    wrapper = (
        "\n    function automatic logic outer(input logic x, y);\n"
        "        outer = choose(x, y);\n"
        "    endfunction"
    )
    inner = "q <= choose(r, l);"
    yield "branch_inner", Task(inner, helper=choose(), guard="l")
    yield (
        "branch_actual",
        Task("q <= r;", "input logic r", "choose(p, t)", choose(), guard="l"),
    )
    yield (
        "branch_nested",
        Task("q <= outer(r, l);", helper=choose() + wrapper, guard="l"),
    )
    yield (
        "branch_sibling",
        Task(
            "q <= r;\nsnapshot <= l;",
            args="choose(p, t), t",
            helper=choose(),
            guard="l",
        ),
    )
    yield "branch_swap", Task(inner, helper=choose("r", "~r"), guard="l")
    yield "branch_negated", Task(inner, helper=choose(test="!GUARD"), guard="l")
    yield "branch_clear", Task(inner, helper=choose("r", "1'b0"), guard="l")

    pos = "if (GUARD) v = r;"
    neg = "if (!GUARD) v = ~r;"
    for name, writes in (
        ("pair_forward", (pos, neg)),
        ("pair_reverse", (neg, pos)),
        ("pair_swap", ("if (GUARD) v = ~r;", "if (!GUARD) v = r;")),
        ("pair_clear", (pos, "if (!GUARD) v = 1'b0;")),
        ("pair_init", ("v = 1'bx;", pos, neg)),
    ):
        yield name, Task("\n".join(("logic v;", *writes, "q <= v;")), guard="l")


def cases(family=None):
    """Every scored receiver has a defined value for every binary launch."""
    rtl = {name: task.render() for name, task in designs()}
    for case in fixtures(HERE / "labels.csv", rtl):
        if family is None or case.family == family:
            yield case


@dataclass(frozen=True)
class Gap:
    name: str
    rtl: str
    values: dict[str, str]
    receiver: str
    task: str = "receive"
    signal: str = "top.receive.v"
    second: bool = False

    @property
    def sources(self):
        # The RTL replay counts a change to X as an observable change.
        # No binary pair labels are exposed for an unwritten value.
        return {d: ("p", "t") for d in self.values}

    @property
    def stage_roles(self):
        return {
            stage: {d: {"p": "data", "t": "control"} for d in self.values}
            for stage in STAGES
        }


def controls():
    """These read an unwritten automatic variable on a binary launch."""
    copy = "(t_i === 1'b1) ? p_i : 1'bx"
    flip = "(t_i === 1'b1) ? ~p_i : 1'bx"
    pair = "(t_i === 1'b1) ? p_i : (t_i === 1'b0) ? ~p_i : 1'bx"
    for name, extra, values in (
        ("gap_single", "", {"q": copy}),
        ("gap_repeated", "if (l) v = ~r;", {"q": flip}),
        ("gap_changed", "l = ~l;\nif (!l) v = ~r;", {"q": flip}),
        (
            "gap_sample",
            "snapshot <= v;\nif (!l) v = ~r;",
            {"q": pair, "snapshot": copy},
        ),
    ):
        body = "\n".join(filter(None, ("logic v;", "if (l) v = r;", extra, "q <= v;")))
        yield Gap(
            name,
            Task(body).render(),
            values,
            "snapshot" if "snapshot" in values else "q",
        )


def references():
    """Reuse the equal-arm controls without scoring them twice."""
    names = {"repeated_not_inner", "repeated_not_actual", "complementary_if"}
    for case in boundaries.cases():
        if case.name in names:
            names.remove(case.name)
            yield case
    if names:
        raise ValueError(f"Missing boundary controls: {names}")


def lowered_q(name, stage):
    # A Verilog mux merges its arms on X/Z. The optimized synchronous
    # reset instead uses a procedural if with the opposite polarity.
    if stage == "opt":
        if name in ("branch_clear", "pair_clear"):
            return "(t_i === 1'b0) ? 1'b0 : p_i"
        if name == "complementary_if":
            return "p_i"
    if name in ("branch_inner", "branch_actual", "branch_nested", "branch_sibling"):
        return "t_i ? ~p_i : p_i"
    if name in ("branch_swap", "branch_negated"):
        return "t_i ? p_i : ~p_i"
    if name == "branch_clear":
        return "t_i ? p_i : 1'b0"
    return None


def verify(samples, tasks, tmp, sat):
    totals = Counter()
    for case in samples:
        observed = replay(case, tmp)
        totals["cases"] += 1
        totals["rtl_vectors"] += len(observed)
        gap = isinstance(case, Gap)
        if gap:
            bit = list(case.values).index(case.receiver)
            unknown = {s for s in ("00", "01", "10", "11") if observed[s][bit] == "x"}
            if unknown != {"00", "10"}:
                raise ValueError(f"{case.name}: unexpected gaps at {unknown}")
        if not sat:
            continue
        if not gap:
            check_sat(case, observed, tmp)
            totals["proofs"] += 4 + boundaries.prove_guards(
                case, tasks[case.name], observed, tmp
            )
        counts = Counter()
        check_stages(case, observed, tmp, counts)
        for stage in STAGES:
            expected = lowered_q(case.name, stage)
            if expected:
                # Check the exact divergent values, including any snapshot.
                rtl = (tmp / f"{stage}.sv").read_text()
                replay(
                    replace(case, rtl=rtl, values={**case.values, "q": expected}), tmp
                )
            elif counts[stage + "_xz_differences"]:
                raise ValueError(f"{case.name}: unexpected X/Z difference at {stage}")
        totals.update(counts)
    return dict(totals)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--sat",
        action="store_true",
        help="also check binary SAT, pin roles and lowered values",
    )
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        tmp = Path(work)
        print("Branches", verify(cases(), dict(designs()), tmp, args.sat))
        print(
            "References",
            verify(references(), dict(boundaries.designs()), tmp, args.sat),
        )
        print("Gaps", verify(controls(), {}, tmp, args.sat))
