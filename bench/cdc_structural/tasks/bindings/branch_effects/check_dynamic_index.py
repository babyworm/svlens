"""Verify dynamic function writes in RTL, proc and synthesized gates."""

import argparse
import csv
import json
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_labels as oracle
    from .dynamic_index import cases, range_cases, shared_cases
else:
    import check_labels as oracle
    from dynamic_index import cases, range_cases, shared_cases

LABELS = Path(__file__).with_name("dynamic_index_labels.csv")


def testbench(width, count, stimulus):
    def ports(signal):
        return ", ".join(f"{signal}[{bit}]" for bit in reversed(range(width)))

    return f"""module tb;
    logic a, b;
    logic [{width - 1}:0] x;
    wire [{width - 1}:0] s;
    wire q, snapshot;
    logic [{width - 1}:0] inputs [0:{count - 1}];
    top dut(a, b, {ports("x")}, {ports("s")}, q, snapshot);
    initial begin
        $readmemb("{stimulus}", inputs);
        a=0; b=0;
        for (integer i=0; i<{count}; ++i) begin
            x=inputs[i];
            #1 a=1; #1 a=0; #1 b=1; #1 b=0; #1 b=1; #1 b=0;
            $display("%b %b %b", x, s, {{q,snapshot}});
        end
    end
endmodule
"""


def check_pins(cwd, case, frontend):
    drivers, launches, captures = oracle.register_pins(cwd, case, frontend, case.sources)
    extras = []
    for dst, pins in case.pin_roles.items():
        todo = [(captures[dst], "data")]
        live, seen = set(), set()
        while todo:
            wire, role = todo.pop()
            if not isinstance(wire, int) or (wire, role) in seen:
                continue
            seen.add((wire, role))
            if wire in launches:
                live.add((launches[wire], role))
                continue
            cell, lane = drivers[wire]
            kind = cell["type"]
            if kind not in (
                "$mux", "$bwmux", "$demux", "$shift", "$neg", "$not", "$and", "$or",
                "$lt", "$ge", "$logic_and", "$sub",
            ):
                raise ValueError(f"{case.name}: unexpected {kind} on {dst}")
            for pin, bits in cell["connections"].items():
                if cell["port_directions"][pin] != "input":
                    continue
                # The native frontend uses a shift and mask. Slang commonly
                # uses a one-hot decoder and a bitwise mux.
                if kind in ("$bwmux", "$and", "$or", "$not") or (kind == "$mux" and pin != "S"):
                    bits = [bits[lane]]
                control = pin == "S" or (kind == "$shift" and pin == "B")
                todo.extend((bit, "control" if control else role) for bit in bits)
        expected = {(s, role) for s, role in pins.items() if role != "absent"}
        # A decoder can feed a lane outside the representable address
        # range. Binary input flips and SAT decide which lanes can change.
        allowed = set()
        if dst == ("snapshot" if case.shared else "q") and not case.addressed:
            allowed.add(("d", "data"))
            if case.store != "bare":
                allowed.add(("t", "control"))
            address_pins = getattr(case, "address_pins", case.sources[-case.width:])
            allowed.update((s, "control") for s in address_pins)
        if expected - live or live - expected - allowed:
            raise ValueError(f"{case.name}: {frontend} {dst}: {live} != {expected}")
        extras.extend(f"{s}->{dst}" for s, _ in sorted(live - expected))
    return extras


def unknown_write(case, bits):
    return case.writes_index(bits[2]) and not set(bits[-case.width:]) <= {"0", "1"}


def verify(out, ranges=False, shared=False):
    if shared:
        return verify_cases(out, shared_cases(), LABELS.with_name("shared_index_labels.csv"))
    if ranges:
        return verify_cases(out, range_cases(), LABELS.with_name("index_range_labels.csv"))
    return verify_cases(out, cases(), LABELS)


def verify_cases(out, samples, labels, *, raw_address=True, pins=check_pins):
    suite = list(samples)
    with labels.open(newline="") as stream:
        if list(csv.reader(stream)) != [list(oracle.FIELDS)] + [
            list(row) for case in suite for row in case.labels
        ]:
            raise ValueError(f"{labels.name} and generated labels disagree")
    counts, structural = Counter(), {}
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        width = len(case.sources)
        vectors = tuple(map("".join, product("01xz", repeat=width)))
        binary = tuple(map("".join, product("01", repeat=width)))
        (cwd / "top.sv").write_text(case.rtl)
        for tb, stimulus, rows in (
            ("tb.sv", "inputs.mem", vectors),
            ("tb_binary.sv", "binary.mem", binary),
        ):
            (cwd / tb).write_text(testbench(width, len(rows), stimulus))
            (cwd / stimulus).write_text("\n".join(rows) + "\n")
        oracle.replay_differences(cwd, case, "top.sv", case.sources, vectors, binary)
        counts.update(designs=1, rtl=len(vectors), binary=len(binary))
        # Forwarded addresses can use payload and guard pins. Their
        # final input bits alone do not identify an unknown index.
        if raw_address:
            valid = range(case.low, case.low + case.size)
            counts["out_of_range_writes"] += sum(
                case.writes_index(v[2]) and case.decode(v[-case.width:]) not in valid for v in binary
            )
            counts["unknown_index_writes"] += sum(unknown_write(case, v) for v in vectors)
        for frontend in ("slang", "native"):
            # Save unmodified proc pins before lowering $bwmux for Icarus.
            extras = oracle.synthesize(
                cwd,
                case,
                frontend,
                sources=case.sources,
                binary=binary,
                lower=("simplemap t:$bwmux",),
                pins=pins,
            )
            if extras:
                structural[case.name + "/" + frontend] = extras
            counts[frontend + "_proofs"] += len(binary)
            for stage in ("proc", "synth"):
                name = frontend + "_" + stage
                diffs = oracle.replay_differences(cwd, case, name + ".sv", case.sources, vectors, binary)
                counts[name + "_binary"] += len(binary)
                counts[name + "_xz_diffs"] += len(diffs)
                if raw_address:
                    counts[name + "_unknown_index_diffs"] += sum(unknown_write(case, v) for v in diffs)
    return {"checked": dict(counts), "proc_only": structural}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep stimuli, netlists and proof logs")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--ranges", action="store_true", help="Check signed addresses and packed bounds")
    group.add_argument("--shared", action="store_true", help="Check writes to a module variable")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        report = verify(args.save or Path(tmp), args.ranges, args.shared)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
