"""Replay ordered nonblocking writes and verify each data and guard role."""

import argparse
import csv
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.tasks.bounded.check_labels import (
    LIMITS,
    Case,
    check_sat,
    replay,
)

# gr and gl mark reads that only control a write. The actual task reads r
# and l in those positions too. A separate experiment drives the guards.
BODIES = {
    "overwritten_data": "q <= r; if (gr) q <= l; if (gr) q <= r;",
    "same_guard": "q <= r; if (gr) q <= r; if (gr) q <= l;",
    "intervening": "q <= r; if (gr) q <= l; if (gl) q <= r; if (gr) q <= r;",
    "guard_only": "q <= r; if (gl) q <= l; if (gl) q <= r;",
    "module_value": "q <= r; if (gl) q <= t; if (gl) q <= r;",
    "live_guard": "q <= 1'b0; if (gr) q <= l; if (gr) q <= r;",
    "default_preserved": "q <= l; if (gr) q <= l; if (gr) q <= r;",
    "distinct_guards": "q <= 1'b0; if (gr) q <= l; if (gl) q <= r;",
    "opposite_guard": "q <= r; if (gr) q <= l; if (~gr) q <= r;",
    "rebound_guard": "logic v; q <= r; v = gr; if (v) q <= l; v = gl; if (v) q <= r;",
    "order": "q <= r ^ l; if (gr) q <= 1'b0; if (gl) q <= r;",
    "late_l": "q <= 1'b1; if (gr) q <= 1'b0; if (gl) q <= r;",
    "late_r": "q <= 1'b1; if (gl) q <= r; if (gr) q <= 1'b0;",
    "two_targets": "q <= r; snapshot <= 1'b0; if (gr) q <= l; if (gr) snapshot <= r;",
    "target_interleave": (
        "q <= 1'b0; snapshot <= 1'b0; if (gr) q <= l; if (gr) snapshot <= l; if (gr) q <= r;"
    ),
    "call_depth": "logic v; v = r; q <= v;",
    "statements": "logic v; v = r ^ l; q <= v; " + "if (gr ^ gl) q <= l; if (gl) q <= r; " * 32,
    "xor_shadow": "q <= r; if (gr ^ gl) q <= l; if (gr ^ gl) q <= r;",
    "not_shadow": "q <= l; if (~gl) q <= r; if (~gl) q <= l;",
    "changed_op": "q <= 1'b1; if (gr | gl) q <= l; if (gr ^ gl) q <= r;",
    "changed_input": "q <= 1'b0; if (gr | gl) q <= l; if (gr | gr) q <= r;",
    "write_barrier": "logic v; " + "v = r ^ l; q <= v; " * 64,
    "expression_depth": "logic v; v = " + "~(" * 5 + "r" + " ^ l)" * 5 + "; q <= v;",
    "expressions": "logic v; v = r; " + "v = (v ^ l) & (v | l); " * 11 + "q <= v;",
}


def design(name, *, split=False):
    body = BODIES[name]
    outputs = "q, snapshot" if "snapshot" in body else "q"
    inputs = "src_clk, dst_clk, p_i, t_i"
    if split:
        inputs += ", gr, gl"
    else:
        body = body.replace("gr", "r").replace("gl", "l")
    task = "mix"
    lines = [
        f"module top(input logic {inputs}, output logic {outputs});",
        "    logic p, t;",
        "    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end",
        "    task automatic mix(input logic r, l);",
        *("        " + part.strip() + ";" for part in body.split(";") if part.strip()),
        "    endtask",
    ]
    if name == "call_depth":
        for i in range(10):
            lines.append(f"    task automatic outer_{i}(input logic a,b); {task}(a ^ b, a); endtask")
            task = f"outer_{i}"
    lines.extend([f"    always_ff @(posedge dst_clk) {task}(p, t);", "endmodule", ""])
    return task, "\n".join(lines)


def cases():
    names = set()
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if name in names or name not in BODIES or None in row or None in row.values():
                raise ValueError(f"Duplicate or invalid case: {row}")
            names.add(name)
            task, rtl = design(name)
            values = {"q": row["q"]}
            roles = {"q": {s: row[s] for s in ("p", "t")}}
            if bool(row["snapshot"]) != ("snapshot" in BODIES[name]):
                raise ValueError(f"Missing or unexpected receiver: {row}")
            if row["snapshot"]:
                values["snapshot"] = row["snapshot"]
                roles["snapshot"] = {s: row["snapshot_" + s] for s in ("p", "t")}
            sources = {}
            for dst, labels in roles.items():
                if set(labels.values()) - {"absent", "data", "control", "both"}:
                    raise ValueError(f"Invalid role: {row}")
                sources[dst] = tuple(s for s, role in labels.items() if role != "absent")
            limit = row["limit"]
            yield Case(
                name=name,
                rtl=rtl,
                task=task,
                sources=sources,
                limit=(limit, LIMITS[limit]) if limit else None,
                second=False,
                logic=any(v not in ("p_i", "t_i") for v in values.values()),
                values=values,
                roles=roles,
            )
    if names != BODIES.keys():
        raise ValueError(f"Missing labels: {BODIES.keys() - names}")


def check_roles(case, actual, tmp, sat):
    _, rtl = design(case.name, split=True)
    outputs = ", ".join("dut." + dst for dst in case.values)
    bench = f"""
module tb;
    logic src_clk=0, dst_clk=0, p_i, t_i, gr, gl;
    top dut(.src_clk, .dst_clk, .p_i, .t_i, .gr, .gl);
    initial for (int i=0; i<16; ++i) begin
        {{p_i, t_i, gr, gl}} = i[3:0];
        #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        $display("%b", {{{outputs}}});
    end
endmodule
"""
    Path(tmp, "test.sv").write_text(rtl + bench)
    subprocess.run(
        ["iverilog", "-g2012", "-s", "tb", "-o", "test", "test.sv"],
        cwd=tmp,
        check=True,
        timeout=10,
    )
    run = subprocess.run(
        ["vvp", "test"],
        cwd=tmp,
        stdout=subprocess.PIPE,
        text=True,
        check=True,
        timeout=10,
    )
    seen = run.stdout.splitlines()
    if len(seen) != 16 or any(len(row) != len(case.values) or set(row) - set("01") for row in seen):
        raise ValueError(f"{case.name}: expected a binary result for every role probe")
    # Probe order is {p, t, gr, gl}. A matching pair of data and guard
    # vectors has a four-bit index of (state << 2) | state.
    for state in range(4):
        if actual[f"{state:02b}"] != seen[5 * state]:
            raise ValueError(f"{case.name}: rejoining guard and data changed the receiver")

    for offset, (dst, labels) in enumerate(case.roles.items()):
        for source, data, guard in (("p", 8, 2), ("t", 4, 1)):
            changes = tuple(
                any(row[offset] != seen[i ^ mask][offset] for i, row in enumerate(seen))
                for mask in (data, guard)
            )
            role = ("absent", "control", "data", "both")[2 * changes[0] + changes[1]]
            if role != labels[source]:
                raise ValueError(f"{case.name} {source}->{dst}: expected {labels[source]}, got {role}")
    if sat:
        Path(tmp, "split.sv").write_text(rtl)
        commands = [
            "read_verilog -sv split.sv",
            "hierarchy -check -top top",
            "proc",
            "check -assert",
        ]
        for i, row in enumerate(seen):
            p, t, gr, gl = f"{i:04b}"
            initial = f"-set-init p {p} -set-init t {t} -set gr {gr} -set gl {gl}"
            proof = " ".join(f"-prove {name} {row[j]}" for j, name in enumerate(case.values))
            commands.append(f"sat -seq 2 {initial} {proof} -prove-skip 1 -verify")
        subprocess.run(["yosys", "-q", "-p", "; ".join(commands)], cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--sat",
        action="store_true",
        help="prove the binary data and guard probes with Yosys",
    )
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as root:
        for example in cases():
            observed = replay(example, root)
            if args.sat:
                check_sat(example, observed, root)
            check_roles(example, observed, root, args.sat)
            print(example.name, example.roles, example.limit or "ordinary")
