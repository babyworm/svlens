"""Check the sensitivity of existing selector fixtures to 11 deliberate errors."""

import argparse
import json
import sys
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .check_dynamic_index import testbench
    from .check_labels import TARGETS, run
    from .constant_index import ConstantIndex
    from .local_index import LocalIndex
else:
    from check_dynamic_index import testbench
    from check_labels import TARGETS, run
    from constant_index import ConstantIndex
    from local_index import LocalIndex

BINARY = tuple(map("".join, product("01", repeat=6)))
SUCCESS = "SAT proof finished - no model found: SUCCESS!"
FAIL = "SAT proof finished - model found: FAIL!"


def edit(rtl, old, new):
    if rtl.count(old) != 1 or old == new:
        raise ValueError(f"expected a single edit of {old!r}")
    return rtl.replace(old, new)


def mutations():
    direct = LocalIndex("direct", 1)
    for name, case, old, new in (
        ("wrong_direct_control", direct, "saved[{a1, a0}]", "saved[{a1, p}]"),
        ("wrong_direct_order", direct, "saved[{a1, a0}]", "saved[{a0, a1}]"),
        ("lost_high_wire", LocalIndex("forward", 3), "{a1, a0}", "{1'b0, a0}"),
        ("overwrite_copied_early", LocalIndex("copy_first", 1),
         "mid = sel;\n        sel = {p, t};", "sel = {p, t};\n        mid = sel;"),
        ("wrong_half", LocalIndex("high", 1), "sel[1] = p;", "sel[0] = p;"),
        ("guard_removed", LocalIndex("guarded_high", 1), "if (t) sel[1]", "sel[1]"),
        ("chain_late", LocalIndex("chain_bit", 1),
         "last = mid;\n        mid[0] = t;", "mid[0] = t;\n        last = mid;"),
        ("low_to_high", ConstantIndex("low_half", 1), "{1'b0, a0}", "{1'b1, a0}"),
        ("removed_mask", ConstantIndex("fixed_high", 3), "sel[1] = 1'b0;", ""),
        ("copied_early", ConstantIndex("fixed_chain", 3),
         "mid[1] = 1'b0;\n        last = mid;", "last = mid;\n        mid[1] = 1'b0;"),
        ("wrong_literal", ConstantIndex("literal", 3), "sel = 2'b11;", "sel = 2'b01;"),
    ):
        yield name, case, edit(case.rtl, old, new)


def simulate(cwd, design, rtl):
    (cwd / f"{design}.sv").write_text(rtl)
    run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", f"{design}.sv", "tb.sv")
    log = run(cwd, "vvp", "sim")
    (cwd / "sim").unlink()
    (cwd / f"{design}.txt").write_text(log)
    rows = {}
    for line in log.splitlines():
        bits, launch, value = line.split()
        if bits != launch or bits in rows or len(value) != 2 or set(value) - set("01"):
            raise ValueError(f"{cwd.name}: invalid capture {line}")
        rows[bits] = value
    if tuple(rows) != BINARY:
        raise ValueError(f"{cwd.name}: incomplete stimuli")
    return rows


def dependencies(case, rows):
    return {(src, dst) for i, src in enumerate(case.sources) for j, dst in enumerate(TARGETS)
            if any(rows[v][j] != rows[v[:i] + "1" + v[i + 1:]][j] for v in BINARY if v[i] == "0")}


def check_proofs(log):
    results = [line.strip() for line in log.splitlines() if line.startswith("SAT proof finished")]
    if results != [SUCCESS, FAIL, SUCCESS]:
        raise ValueError("expected a passing original, a counterexample and a confirmed new capture")


def prove(cwd, case, bits, before, after, frontend):
    read = "read_slang --top top" if frontend == "slang" else "read_verilog -sv"
    setup = ["hierarchy -top top", "proc", "check -assert", "simplemap t:$bwmux"]
    initial = " ".join(f"-set-init {s} {v}" for s, v in zip(case.sources, bits))

    def sat(expected, mode):
        return (f"sat -seq 2 {initial} -prove-skip 1 -prove q {expected[0]} "
                f"-prove snapshot {expected[1]} -{mode}")

    # Require the same counterexample from both frontends. Tool errors remain fatal.
    script = [
        f"{read} original.sv", *setup, sat(before, "verify"), "design -reset",
        f"{read} mutant.sv", *setup, sat(before, "falsify"), sat(after, "verify"),
    ]
    (cwd / f"{frontend}.ys").write_text("\n".join(script) + "\n")
    plugin = ["-m", "slang"] if frontend == "slang" else []
    log = run(cwd, "yosys", "-Q", "-T", *plugin, f"{frontend}.ys")
    (cwd / f"{frontend}.log").write_text(log)
    check_proofs(log)


def compare_routes(binary, suite):
    sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
    from bench.cdc_structural.score.route_pairs import observe
    from bench.cdc_structural.score.score import analyze

    def matches(rtl, expected):
        _, net = analyze(binary, rtl, ["--network-json"], graph=True)
        actual = [(s, d, route["role"]) for (s, d), paths in observe(net).items() for route in paths]
        return sorted(actual) == expected

    result = {"original_mismatch": [], "mutant_matches_original": []}
    for name, case, changed in suite:
        expected = sorted(("top." + s, "top." + d, r) for _, s, d, _, _, r, _ in case.labels if r != "absent")
        if not matches(case.rtl, expected):
            result["original_mismatch"].append(name)
        if matches(changed, expected):
            result["mutant_matches_original"].append(name)
    return result


def verify(out, binary=None):
    suite = list(mutations())
    witnesses = {}
    unchanged = []
    for name, case, changed in suite:
        cwd = out / name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "inputs.mem").write_text("\n".join(BINARY) + "\n")
        (cwd / "tb.sv").write_text(testbench(len(case.sources), len(BINARY), "inputs.mem"))
        base = simulate(cwd, "original", case.rtl)
        mutant = simulate(cwd, "mutant", changed)
        labeled = {(s, d) for _, s, d, _, _, r, _ in case.labels if r != "absent"}
        if base != {v: case.expected(*v) for v in BINARY} or dependencies(case, base) != labeled:
            raise ValueError(f"{name}: original does not match its labels")
        bits = next((v for v in BINARY if base[v] != mutant[v]), None)
        if bits is None:
            raise ValueError(f"{name}: mutation did not change any binary capture")
        for frontend in ("slang", "native"):
            prove(cwd, case, bits, base[bits], mutant[bits], frontend)
        witnesses[name] = {"case": case.name, "inputs": bits, "original": base[bits], "mutant": mutant[bits]}
        if dependencies(case, mutant) == labeled:
            unchanged.append(name)
    report = {
        "mutation_checks": len(witnesses),
        "confirmed_by": ["iverilog", "yosys-slang", "yosys-native"],
        "unchanged_pairs": unchanged,
        "witnesses": witnesses,
    }
    if binary:
        report["svlens"] = compare_routes(binary.resolve(), suite)
    return report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, stimuli, captures and SAT logs")
    parser.add_argument("--svlens", type=Path, help="Also compare FF pairs and roles against the original")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp), args.svlens), indent=2))


if __name__ == "__main__":
    main()
