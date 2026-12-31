"""Verify which caller writes survive a task call on the same clock edge."""

import argparse
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bindings.actuals.check_labels import fixtures, verify
from bench.cdc_structural.tasks.bindings.check_labels import Task

SELECT = "if (GUARD) q <= r; else q <= 1'b0;"
DIRECT = SELECT + "\nsnapshot <= l;"
EARLIER = "snapshot <= p;"


@dataclass(frozen=True)
class ScheduledTask(Task):
    before: str = ""
    after: str = ""

    def render(self, force=None):
        rtl = super().render(force)
        if not self.before and not self.after:
            return rtl
        # Both writes must stay in one process to define their order.
        call = f"receive({self.args});"
        if rtl.count(call) != 1:
            raise ValueError("Expected exactly one task call")
        statements = "\n".join("        " + s for s in (self.before, call, self.after) if s)
        return rtl.replace(call, f"begin\n{statements}\n    end")


def designs():
    for name, body in (
        ("direct", DIRECT),
        ("scalar", "logic v;\nv = 1'b0;\nif (GUARD) v = r;\nq <= v;\nsnapshot <= l;"),
        ("partial", "logic [0:1] v;\nv = {1'b0,l};\nif (GUARD) v[0] = r;\nq <= v[0];\nsnapshot <= v[1];"),
        ("case", "case (GUARD)\n    1'b1: q <= r;\n    default: q <= 1'b0;\nendcase\nsnapshot <= l;"),
    ):
        yield "pred_" + name, ScheduledTask(body, guard="l")
        yield "pred_" + name + "_stale", ScheduledTask(body, guard="l", before=EARLIER)

    clear = "if (GUARD) q <= 1'b0;"
    yield "pred_single_keep", ScheduledTask(clear, guard="l", before="q <= p;")
    yield "pred_single_swap", ScheduledTask(clear, args="t, p", guard="l", selector="p", before="q <= t;")
    yield "pred_single_drop", ScheduledTask("q <= l;", before="q <= p;")


def control_designs():
    yield "pred_reversed", ScheduledTask(DIRECT, guard="l", after=EARLIER)
    yield "pred_keep", ScheduledTask(SELECT + "\nif (GUARD) snapshot <= 1'b0;", guard="l", before=EARLIER)
    yield "pred_swapped", ScheduledTask(DIRECT, args="t, p", guard="l", selector="p", before="snapshot <= t;")


def cases(family=None):
    sources = {name: task.render() for name, task in designs()}
    for case in fixtures(HERE / "labels.csv", sources):
        if family is None or family == case.family:
            yield case


def controls():
    yield from fixtures(HERE / "controls.csv", {name: task.render() for name, task in control_designs()})


def check_relations(samples, changes):
    direct = samples["pred_direct"]
    for name, observed in samples.items():
        if not name.startswith("pred_single_") and observed != direct:
            raise ValueError(f"{name}: an equivalent schedule changed a receiver")
    for state, (q, _) in direct.items():
        p, t = state
        if samples["pred_single_keep"][state] != ("0" if t == "1" else p):
            raise ValueError(f"{state}: a single guarded update must retain the earlier value when skipped")
        if samples["pred_single_swap"][state] != samples["pred_single_keep"][t + p]:
            raise ValueError(f"{state}: a single guarded update must also swap roles")
        if samples["pred_single_drop"][state] != t:
            raise ValueError(f"{state}: an unconditional update must always win")
        if changes["pred_reversed"][state] != q + p:
            raise ValueError(f"{state}: the last caller write must win")
        if changes["pred_keep"][state] != q + ("0" if t == "1" else p):
            raise ValueError(f"{state}: preserve the caller write when the task skips its write")
        if changes["pred_swapped"][state] != direct[t + p]:
            raise ValueError(f"{state}: the two launch roles must swap")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sat", action="store_true", help="prove binary states and trace pins")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        tmp = Path(work)
        baseline = verify("Predecessors", cases(), dict(designs()), tmp, args.sat)
        contrasts = verify("Controls", controls(), dict(control_designs()), tmp, args.sat)
        check_relations(baseline, contrasts)
