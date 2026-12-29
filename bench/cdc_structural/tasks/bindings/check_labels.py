"""Short automatic task bindings and their independently checked receiver values."""

import argparse
import csv
import sys
import tempfile
from dataclasses import dataclass, replace
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.tasks.bindings.check_pins import check_pins
from bench.cdc_structural.tasks.bounded.check_labels import Case as BoundedCase
from bench.cdc_structural.tasks.bounded.check_labels import check_sat, replay


@dataclass
class Case(BoundedCase):
    family: str
    pin_roles: dict[str, dict[str, str]]
    split: tuple[int, int] | None


@dataclass(frozen=True)
class Task:
    body: str
    inputs: str = "input logic r, l"
    args: str = "p, t"
    helper: str = ""
    guard: str = ""
    selector: str = "t"

    def render(self, force=None):
        # Keep all occurrences of one selector tied together. Forcing a
        # guard must leave reads of the same signal on the data side intact.
        guard = self.guard if force is None else f"1'b{force}"
        outputs = "q, snapshot" if "snapshot" in self.body else "q"
        lines = [
            f"module top(input logic src_clk, dst_clk, p_i, t_i, output logic {outputs});",
            "    logic p, t;",
            "    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end",
        ]
        if self.helper:
            lines.append("    " + self.helper)
        lines.extend(
            [
                f"    task automatic receive({self.inputs});",
                *("        " + line for line in self.body.splitlines()),
                "    endtask",
                f"    always_ff @(posedge dst_clk) receive({self.args});",
                "endmodule",
                "",
            ]
        )
        return "\n".join(lines).replace("GUARD", guard)


def designs():
    update = "snapshot <= r; r = l; q <= r;"
    yield "direct_copy", Task("q <= l; snapshot <= r;")
    yield "replace_input", Task(update)
    yield "read_updated_input", Task("snapshot <= r; r = r; r = l; r = r; q <= r;")
    yield "swap_inputs", Task(update, args="t, p")
    yield "update_input", Task("snapshot <= r; r ^= l; q <= r;")
    yield "independent_copies", Task("r = 1'b0; snapshot <= l; q <= r;", args="p, p")
    yield "save_before_write", Task("logic v; v = l; l = r; q <= v; snapshot <= l;")
    yield (
        "nested_input",
        Task("snapshot <= r; r = l; take(r);", helper="task automatic take(input logic x); q <= x; endtask"),
    )
    yield "caller_unchanged", Task("r = l; q <= r; snapshot <= p;")

    high_low = "q <= v[1]; snapshot <= v[0];"
    yield "packed_actual", Task("logic [1:0] v; v = r; " + high_low, "input logic [1:0] r", "{p, t}")
    for name, dim, rhs in (
        ("concat_descending", "[1:0]", "{r, l}"),
        ("concat_ascending", "[0:1]", "{r, l}"),
        ("concat_swapped", "[1:0]", "{l, r}"),
        ("replicate", "[1:0]", "{2{l}}"),
        ("truncate_concat", "[1:0]", "{l, r, l}"),
    ):
        yield name, Task(f"logic {dim} v; v = {rhs}; " + high_low)
    yield "write_lanes", Task("logic [1:0] v; v[1] = r; v[0] = l; " + high_low)
    yield "replace_lane", Task("logic [1:0] v; v = {r, l}; snapshot <= v[0]; v[0] = r; q <= v[0];")

    for name, formal, rhs in (
        ("signed_formal", "signed [1:0]", "r"),
        ("unsigned_formal", "[1:0]", "r"),
        ("ascending_formal", "signed [0:1]", "r"),
        ("as_signed", "[1:0]", "$signed(r)"),
        ("as_unsigned", "signed [1:0]", "$unsigned(r)"),
        ("ascending_signed", "[0:1]", "$signed(r)"),
        ("size_cast", "signed [1:0]", "4'(r)"),
        ("signed_actual", "signed [1:0]", "r"),
    ):
        args = "$signed({p, t})" if name == "signed_actual" else "{p, t}"
        yield (
            name,
            Task(f"logic [3:0] v; v = {rhs}; q <= v[3]; snapshot <= v[0];", f"input logic {formal} r", args),
        )

    for name, body in (
        ("if_direct", "if (GUARD) q <= r; else q <= 1'b0;"),
        ("if_local", "logic v; if (GUARD) v = r; else v = 1'b0; q <= v;"),
        ("if_default", "logic v; v = 1'b0; if (GUARD) v = r; q <= v;"),
        ("ternary", "q <= GUARD ? r : 1'b0;"),
        ("read_before_if", "logic v; v = r; q <= v; if (GUARD) v = 1'b0; snapshot <= v;"),
        ("read_after_if", "logic v; v = r; if (GUARD) v = 1'b0; q <= v; v = r; snapshot <= v;"),
        ("case_direct", "case (GUARD) 1'b1: q <= r; default: q <= 1'b0; endcase"),
        ("case_local", "logic v; case (GUARD) 1'b1: v = r; default: v = 1'b0; endcase q <= v;"),
        ("casez_direct", "casez (GUARD) 1'b1: q <= r; default: q <= 1'b0; endcase"),
        ("equal_arms", "if (GUARD) q <= r; else q <= r;"),
        ("repeat_true", "if (GUARD) begin if (GUARD) q <= r; else q <= l; end else q <= r;"),
        ("repeat_false", "if (GUARD) q <= r; else begin if (GUARD) q <= l; else q <= r; end"),
        ("repeat_control", "if (GUARD) begin if (GUARD) q <= r; else q <= l; end else q <= 1'b0;"),
    ):
        yield name, Task(body, guard="l")
    for name, args in (
        ("alias_t", "p, p, t"),
        ("alias_p", "t, t, p"),
        ("fixed_false", "p, t, 1'b0"),
        ("fixed_true", "p, t, 1'b1"),
    ):
        if name.startswith("alias"):
            yield (
                name,
                Task(
                    "if (GUARD) q <= r; else q <= l;",
                    "input logic r, l, sel",
                    args,
                    guard="sel",
                    selector=args[-1],
                ),
            )
        else:
            yield name, Task("if (sel) q <= r; else q <= l;", "input logic r, l, sel", args)

    for name, value in (
        ("first", "a"),
        ("last", "b"),
        ("xor", "a ^ b"),
        ("constant", "1'b0"),
        ("global", "t"),
        ("global_xor", "a ^ t"),
        ("global_mux", "GUARD ? a : 1'b0"),
    ):
        hidden = name.startswith("global")
        params = "a" if hidden else "a, b"
        helper = f"function automatic logic choose(input logic {params}); choose = {value}; endfunction"
        guard = "t" if "GUARD" in helper else ""
        names = "r" if hidden else "r, l"
        actuals = "p" if hidden else "p, t"
        yield name + "_inner", Task(f"q <= choose({names});", "input logic " + names, actuals, helper, guard)
        yield name + "_actual", Task("q <= r;", "input logic r", f"choose({actuals})", helper, guard)


def cases(family=None):
    tasks = dict(designs())
    with (HERE / "guard_pins.csv").open(newline="") as stream:
        pins = {}
        for row in csv.DictReader(stream):
            if row["name"] in pins or row["name"] not in tasks:
                raise ValueError(f"Duplicate or unknown pin case: {row}")
            pins[row["name"]] = row
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if name not in tasks or None in row or None in row.values():
                raise ValueError(f"Duplicate or invalid case: {row}")
            task = tasks.pop(name)
            if family is not None and family != row["family"]:
                continue
            if bool(row["snapshot"]) != ("snapshot" in task.body):
                raise ValueError(f"Wrong receiver set: {row}")
            values, sources, roles = {}, {}, {}
            for dst, prefix in (("q", ""), ("snapshot", "snapshot_")):
                if not row[dst]:
                    continue
                values[dst] = row[dst]
                labels = {s: row[prefix + s] for s in ("p", "t")}
                if set(labels.values()) - {"data", "control", "absent"}:
                    raise ValueError(f"Invalid roles: {row}")
                if any(
                    role == "control" and not (task.guard and task.selector == s)
                    for s, role in labels.items()
                ):
                    raise ValueError(f"Control label lacks a selector: {row}")
                roles[dst] = labels
                sources[dst] = tuple(s for s, role in labels.items() if role != "absent")
            pin_roles = {dst: labels.copy() for dst, labels in roles.items()}
            split = None
            if name in pins:
                pin = pins[name]
                pin_roles[pin["dest"]][pin["source"]] = pin["pin_role"]
                split = int(pin["outer"]), int(pin["inner"])
                if set(split) != {0, 1} or task.body.count("GUARD") != 2:
                    raise ValueError(f"Invalid split guard probe: {pin}")
            yield Case(
                name=name,
                rtl=task.render(),
                task="receive",
                sources=sources,
                limit=None,
                second=False,
                logic=any(v not in ("p_i", "t_i") for v in values.values()),
                values=values,
                roles=roles,
                family=row["family"],
                pin_roles=pin_roles,
                split=split,
            )
    if tasks:
        raise ValueError(f"Missing labels: {list(tasks)}")


def verify(case, task, tmp, sat):
    observed = replay(case, tmp)
    if not sat:
        return
    check_pins(case, tmp)
    check_sat(case, observed, tmp)
    if not task.guard:
        return
    # Changing just the guard must affect only its labeled control paths.
    # For unreachable arms, a read of the same launch as data stays inert.
    mask = 2 if task.selector == "p" else 1
    for force in (0, 1):
        table = {}
        for state in range(4):
            actual = f"{state:02b}"
            selected = f"{(state & ~mask) | (force * mask):02b}"
            table[actual] = "".join(
                observed[selected if labels[task.selector] == "control" else actual][i]
                for i, labels in enumerate(case.roles.values())
            )
        check_sat(replace(case, rtl=task.render(force)), table, tmp)
    if case.split:
        # Opposite arrival orders can select an otherwise unreachable arm.
        # In these three probes that arm captures the data occurrence of t.
        outer, inner = case.split
        path = replace(task, body=task.body.replace("GUARD", f"1'b{outer}", 1))
        check_sat(replace(case, rtl=path.render(inner)), {f"{s:02b}": str(s & 1) for s in range(4)}, tmp)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--sat", action="store_true", help="check binary receiver and forced guard states with Yosys"
    )
    args = parser.parse_args()
    by_name = dict(designs())
    with tempfile.TemporaryDirectory() as root:
        for example in cases():
            verify(example, by_name[example.name], root, args.sat)
            print(example.family, example.name, example.roles, example.pin_roles)
