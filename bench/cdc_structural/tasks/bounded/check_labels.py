"""Replay all binary and X/Z inputs for bounded automatic-task examples."""

import argparse
import csv
import subprocess
import tempfile
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
LIMITS = {"call_depth": 8, "forwarding": 128, "statements": 128, "expression_depth": 8, "expressions": 16384}
DEEP_LIMITS = {"call_depth": 16, "forwarding": 512, "statements": 512, "expression_depth": 32, "expressions": 524288}
# Four-state reference expressions independent of task-local substitution.
VALUES = {
    "p": "p_i",
    "t": "t_i",
    "logic_p": "p_i | p_i",
    "logic_t": "t_i & t_i",
    "not_p": "~p_i",
    "not_t": "~t_i",
    "xor": "p_i ^ t_i",
    "and": "p_i & t_i",
    "guarded": "(t_i === 1'b1) ? (p_i ^ t_i) : p_i",
    "scheduled": "(t_i === 1'b1) ? p_i : (p_i === 1'b1) ? t_i : p_i ^ t_i",
}


@dataclass
class Case:
    name: str
    rtl: str
    task: str
    sources: dict
    limit: tuple | None
    second: bool
    logic: bool
    values: dict
    roles: dict[str, dict[str, str]]


def design(row):
    form, count = row["form"], int(row["count"])
    task = "mix"
    wrappers = []
    data = "v = r;"
    if form in ("forward", "forward_xor", "swap", "branched", "block_swap", "invert_call", "invert_swap", "deep_receiver"):
        if form in ("branched", "forward_xor"):
            data += " v = v ^ l;"
        elif form == "deep_receiver":
            data = "v = " + " ^ ".join("rl" * 9) + ";"
        for index in range(count):
            args = "b, a" if form in ("swap", "block_swap") else "~a, b" if form == "invert_call" else "a, b"
            if form == "invert_swap":
                args = "~b, a"
            call = f"{task}({args});"
            if form == "branched":
                call = f"if (b) {call} else q <= a;"
            elif form == "block_swap":
                call = f"begin {call} end"
            task = f"outer_{index}"
            wrappers.append(f"task automatic {task}(input logic a,b); {call} endtask")
    elif form in ("repeat", "last", "snapshot"):
        data = "v = r; " * count
        if form == "last":
            data += "v = l;"
        elif form == "snapshot":
            data = "v = r; snapshot <= v; " + "v = l; " * count
    elif form in ("invert", "invert_xor"):
        expr = "r ^ l" if form == "invert_xor" else "r"
        data = "v = " + "~(" * count + expr + ")" * count + ";"
    elif form in ("or", "and", "or_xor"):
        start = {"or": "r", "and": "l", "or_xor": "r ^ l"}[form]
        op = "&" if form == "and" else "|"
        data = f"v = {start}; " + f"v = v {op} v; " * count
    elif form == "scheduled":
        # The last pair of conditional writes overrides every earlier pair.
        data = "v = r ^ l; q <= v; " + "if (r) q <= l; if (l) q <= r; " * count
    elif form == "xor_chain":
        data = "v = " + " ^ ".join("rl"[i % 2] for i in range(count)) + ";"
    elif form == "branch_tree":
        data += " v = (v | l) & (v & l);" * count
    else:
        raise ValueError(form)

    second = row["second"] == "1"
    output = "qq" if second else "q"
    if row["snapshot"]:
        output += ", snapshot"
    statements = data.strip() + ("" if form == "scheduled" else " q <= v;")
    lines = [
        f"module top(input logic src_clk, dst_clk, p_i, t_i, output logic {output});",
        "    logic p, t;",
        "    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end",
    ]
    if second:
        lines.append("    logic q;")
    lines.extend(
        [
            "    task automatic mix(input logic r, l);",
            "        logic v;",
            *("        " + part.strip() + ";" for part in statements.split(";") if part.strip()),
            "    endtask",
            *("    " + wrapper for wrapper in wrappers),
            f"    always_ff @(posedge dst_clk) {task}(p, t);",
        ]
    )
    if second:
        lines.append("    always_ff @(posedge dst_clk) qq <= q;")
    return task, "\n".join(lines + ["endmodule", ""])


def cases(*, boundaries=False, deep=False):
    names = set()
    path = "deep.csv" if deep else "boundaries.csv" if boundaries else "labels.csv"
    limits = DEEP_LIMITS if deep else LIMITS
    with (HERE / path).open() as stream:
        for row in csv.DictReader(stream):
            if row["name"] in names or row["second"] not in ("0", "1"):
                raise ValueError(f"Duplicate or invalid case: {row}")
            names.add(row["name"])
            task, rtl = design(row)
            values = {"q": VALUES[row["value"]]}
            if row["snapshot"]:
                values["snapshot"] = VALUES[row["snapshot"]]
            sources = {dst: tuple(s for s in ("p", "t") if s + "_i" in expr) for dst, expr in values.items()}
            roles = {dst: {src: "data" if src in active else "absent" for src in ("p", "t")}
                     for dst, active in sources.items()}
            if row["value"] == "guarded":
                roles["q"]["t"] = "both"
            if row["value"] == "scheduled":
                roles["q"] = {"p": "both", "t": "both"}
            limit = row["limit"]
            yield Case(
                row["name"],
                rtl,
                task,
                sources,
                (limit, limits[limit]) if limit else None,
                row["second"] == "1",
                row["value"] not in ("p", "t"),
                values,
                roles,
            )


def replay(case, tmp):
    comparisons = "\n".join(
        f'        if (dut.{dst} !== ({expr})) $fatal(1, "{case.name} {dst} failed for %b%b", p_i, t_i);'
        for dst, expr in case.values.items()
    )
    follow = ""
    if case.second:
        follow = f"""
        #1 dst_clk=1; #1 dst_clk=0;
        if (dut.qq !== ({case.values["q"]})) $fatal(1, "{case.name} wrong second stage");
"""
    outputs = ", ".join("dut." + name for name in case.values)
    bench = f"""
module tb;
    logic src_clk=0, dst_clk=0, p_i, t_i;
    top dut(.src_clk, .dst_clk, .p_i, .t_i);

    function automatic logic drive(input integer n);
        case (n)
            0: drive = 1'b0;
            1: drive = 1'b1;
            2: drive = 1'bx;
            3: drive = 1'bz;
        endcase
    endfunction

    initial for (int i=0; i<16; ++i) begin
        p_i = drive(i/4);
        t_i = drive(i%4);
        #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
{comparisons}
        $display("%b%b %b", p_i, t_i, {{{outputs}}});
{follow}
    end
endmodule
"""
    Path(tmp, "test.sv").write_text(case.rtl + bench)
    subprocess.run(
        ["iverilog", "-g2012", "-s", "tb", "-o", "test", "test.sv"], cwd=tmp, timeout=10, check=True
    )
    result = subprocess.run(
        ["vvp", "test"], cwd=tmp, stdout=subprocess.PIPE, text=True, timeout=10, check=False
    )
    if result.returncode:
        raise ValueError(result.stdout.strip())
    observed = dict(line.split() for line in result.stdout.splitlines())
    if len(observed) != 16:
        raise ValueError(f"Missing launch vectors in {case.name}")
    for bit, dst in enumerate(case.values):
        binary = [observed[f"{i:02b}"][bit] for i in range(4)]
        active = tuple(
            s for s, mask in (("p", 2), ("t", 1)) if any(binary[i] != binary[i ^ mask] for i in range(4))
        )
        if active != case.sources[dst]:
            raise ValueError(f"{case.name} {dst}: expected {case.sources[dst]}, got {active}")
    return observed


def check_sat(case, observed, tmp):
    # Start at the launch FFs. The first capture uses their current state,
    # even if the next SAT step changes the unconstrained launch inputs.
    Path(tmp, "top.sv").write_text(case.rtl)
    commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "proc", "check -assert"]
    for state in range(4):
        bits = observed[f"{state:02b}"]
        initial = f"-set-init p {state >> 1} -set-init t {state & 1}"
        proof = " ".join(f"-prove {name} {bits[i]}" for i, name in enumerate(case.values))
        commands.append(f"sat -seq 2 {initial} {proof} -prove-skip 1 -verify")
        if case.second:
            commands.append(f"sat -seq 3 {initial} -prove qq {bits[0]} -prove-skip 2 -verify")
    subprocess.run(["yosys", "-q", "-p", "; ".join(commands)], cwd=tmp, check=True, timeout=20)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sat", action="store_true", help="also check binary launch states with Yosys")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--boundaries", action="store_true", help="replay the forwarding boundary set")
    group.add_argument("--deep", action="store_true", help="replay the larger task budget boundary set")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        for example in cases(boundaries=args.boundaries, deep=args.deep):
            observed = replay(example, tmp)
            if args.sat:
                check_sat(example, observed, tmp)
            print(example.name, example.sources, example.limit or "recoverable")
