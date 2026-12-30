# SPDX-License-Identifier: MIT
"""Prove conditional capture bounds on the extracted Earlgrey clock and USB logic."""

import argparse
import csv
import hashlib
import json
import shutil
import subprocess
import sys
from itertools import product
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[3]))

from bench.opentitan.hold_flash.flash import yosys
from bench.opentitan.hold_usb_clocks import usb_clocks as clocks
from bench.opentitan.hold_usb_idle.usb_idle import require
from bench.opentitan.hold_usb_roots.steady.extract import project


def bounds():
    """Overapproximate the synchronized ACK by a fresh choice on every IO rise."""
    def rise(q, count, steps):
        for i, step in enumerate(steps, 1):
            toggle = count or step
            q, count = q ^ toggle, not toggle
            if q and toggle:
                return i
        raise ValueError("No generated rise within four IO edges")

    first, following = set(), set()
    for steps in product((0, 1), repeat=4):
        for q, count in product((0, 1), repeat=2):
            first.add(rise(q, count, steps))
        # After every rising edge the output is high and the counter is clear.
        following.add(rise(1, 0, steps))
    return first, following


def solve(text):
    result = subprocess.run(["z3", "-in", "-smt2"], input=text, capture_output=True, text=True, timeout=60,
                            check=False)
    require(result.returncode == 0, result.stdout + result.stderr)
    return result.stdout.splitlines()


def controls(net, ports):
    commands = [net, "(declare-const s |core_s|)", "(assert (|core_h| s))"]
    for name, port in ports.items():
        if name == "free":
            continue
        width = len(port["bits"])
        kind = "Bool" if width == 1 else f"(_ BitVec {width})"
        commands.append(f"(define-fun {name} () {kind} (|core_n {name}| s))")
    commands.append((HERE / "controls.smt2").read_text())
    return "\n".join(commands)


def history(net, high, override=False):
    """Advance only on passed USB rises. All untracked inputs stay free on each rise."""
    commands = [net]
    for n in range(17):
        commands.extend((f"(declare-const s{n} |core_s|)", f"(assert (|core_h| s{n}))"))
        if n == 0:
            continue
        old = f"s{n-1}"
        commands.append(f"(assert (= (|core_n override_q| {old}) {str(override).lower()}))")
        if n <= 12:
            value = "true" if 6 < n <= 6 + high else "false"
            commands.append(f"(assert (= (|core_n vbus| {old}) {value}))")
        for key in ("first", "second", "history", "power", "link"):
            commands.append(f"(assert (= (|core_n {key}_q| s{n}) (|core_n {key}_d| {old})))")
    return commands


def samples(net, high, override=False):
    commands = history(net, high, override)
    # s0 has arbitrary filter, pipeline and link state. sN follows USB update N.
    goals = [f"(= (|core_n link_q| s{n}) #b000)" for n in (13, 14)]
    if high == 6:
        goals.extend(["(= (|core_n link_q| s15) #b001)", "(distinct (|core_n link_q| s16) #b000)"])
    else:
        goals.extend(f"(= (|core_n link_q| s{n}) #b000)" for n in (15, 16))
    commands.extend(["(check-sat)", "(assert (not (and " + " ".join(goals) + ")))", "(check-sat)"])
    return "\n".join(commands)


def flags(net, high):
    """Compare FF1's sampled word at adjacent system edges P and C."""
    commands = history(net, high)
    commands.append("(check-sat)")

    def word(n):
        return f"(|core_n link_q| s{n})"

    def check(goal):
        commands.extend(("(push)", f"(assert {goal})", "(check-sat)", "(pop)"))

    # P records the input and clears the change flag. Each intervening
    # USB update can set the flag even if a later update undoes it.
    for p, c in ((13, 15), (14, 15), (14, 16)):
        transitions = [f"(distinct {word(n-1)} {word(n)})" for n in range(p+1, c+1)]
        late = "(or " + " ".join(transitions) + ")"
        changed = f"(distinct {word(p)} {word(c)})"
        check(f"(not (and {late} {changed}))" if high == 6 else f"(or {late} {changed})")
    if high == 6:
        # A SAT query needs the actual modes, even though the preceding
        # universal checks already hold with these inputs left free.
        for n in range(17):
            commands.append(f"(assert (and (= (|core_n scan| s{n}) #b0101) "
                            f"(not (|core_n clk_we| s{n})) (not (|core_n usb_we| s{n})) "
                            f"(not (|core_n override_q| s{n}))))")
        for final in ("010", "001"):
            check(f"(and (= {word(14)} #b000) (= {word(15)} #b001) (= {word(16)} #b{final}))")
    return "\n".join(commands)


def run(dut, out):
    clocks.check_sources(clocks.FILELIST.read_text())
    out.mkdir(parents=True)
    shutil.copyfile(dut, out / "dut.v")
    digest = hashlib.sha256((out / "dut.v").read_bytes()).hexdigest()
    (out / "dut.sha256").write_text(digest + "  dut.v\n")
    yosys(out, "import", "read_verilog dut.v\nhierarchy -top dut\nproc\nopt_clean\nwrite_json net.json\n")
    cut = project(json.loads((out / "net.json").read_bytes())["modules"]["dut"])
    (out / "core.json").write_text(json.dumps({"modules": {"core": cut}}))
    yosys(out, "cone", "read_json core.json\nhierarchy -top core\nproc\nopt_clean\ncheck -assert\n"
          "setundef -anyseq\nwrite_smt2 -wires core.smt2\n")
    net = (out / "core.smt2").read_text()
    scripts = {"controls": controls(net, cut["ports"]), "timing": (HERE / "timing.smt2").read_text(),
               "six": samples(net, 6), "five": samples(net, 5),
               "six_flags": flags(net, 6), "five_flags": flags(net, 5)}
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    require(set(scripts) == {r["proof"] for r in rows}, "Proof list changed")
    observed = []
    for key, script in scripts.items():
        (out / f"{key}.smt2").write_text(script)
        answers = solve(script)
        (out / f"{key}.log").write_text("\n".join(answers) + "\n")
        labels = [r for r in rows if r["proof"] == key]
        require(answers == [r["result"] for r in labels], f"{key} returned {answers}")
        observed.extend({**r, "result": answer} for r, answer in zip(labels, answers, strict=True))
        if key == "controls":
            require(bounds() == ({1, 2, 3, 4}, {2, 3, 4}), "Unverified divider bounds")
    with (out / "observed.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, rows[0].keys(), lineterminator="\n")
        writer.writeheader()
        writer.writerows(observed)
    print(f"PASS {len(cut['cells'])} cells, {len(rows)} SMT results, conditional capture after USB 15 or 16")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dut", type=Path, required=True, help="trusted hold_usb_clocks/dut.v")
    parser.add_argument("--output", type=Path, required=True, help="new proof directory")
    args = parser.parse_args()
    run(args.dut, args.output)
