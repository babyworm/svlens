"""Prove two timer source invariants and replay the interrupt test register."""

import argparse
import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

if __package__:
    from .grade import grade, labels, mode
else:
    from grade import grade, labels, mode

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent


def inputs(work):
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, path = line.split()
        if hashlib.sha256((ROOT / path).read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected source {path}")
    ip = ROOT / ".ot-src/hw/ip"
    prim = ip / "prim/rtl"
    generated = ROOT / "filelists/generated/top_earlgrey"
    # The timer needs only the four-bit life-cycle interface type and code words.
    package = (ip / "lc_ctrl/rtl/lc_ctrl_pkg.sv").read_text().splitlines()
    (work / "interface.sv").write_text("// Copyright lowRISC contributors.\n"
        "// SPDX-License-Identifier: Apache-2.0\npackage lc_ctrl_pkg;\n"
        + "\n".join(package[33:40]) + "\nendpackage\n")
    return ["-DSYNTHESIS", "-I" + str(prim), str(work / "interface.sv"),
            str(ip / "aon_timer/rtl/aon_timer_core.sv"), str(prim / "prim_intr_hw.sv"),
            str(prim / "prim_subreg_arb.sv"), str(prim / "prim_subreg.sv"),
            str(generated / "prim_flop.sv"), str(generated / "prim_flop_2sync.sv"),
            str(ip / "rv_plic/rtl/rv_plic_gateway.sv"), str(HERE / "timer_irq.sv")]


def cut(net):
    # Check reset bases in the unmodified graph. Replace every Q with a free
    # input, including the counter, threshold, pause and PLIC registers.
    wires = {k: v["bits"] for k, v in net["netnames"].items()}
    names = ("enabled", "state", "irq", "u_sync_wkup_intr.intq", "u_sync_wdog_intr.intq", "synced")
    kept = [bit for name in names for bit in wires[name]]
    if len(kept) != 10 or len(set(kept)) != 10:
        raise ValueError("Expected ten distinct state bits")
    clocks = {bit: "aon" for bit in kept[:6]}
    clocks.update({bit: "io" for bit in kept[6:]})
    clocks.update({bit: "plic" for bit in wires["u_gateway.src_q"]})
    drivers, other = {}, []
    for name, cell in list(net["cells"].items()):
        if "dff" not in cell["type"]:
            continue
        if cell["type"] != "$aldff":
            raise ValueError(f"Unexpected storage {name}")
        pins, params = cell["connections"], cell["parameters"]
        for lane, bit in enumerate(pins["Q"]):
            if bit in drivers:
                raise ValueError("Multiple drivers")
            drivers[bit] = pins["D"][lane]
            if bit not in kept:
                other.append(bit)
            if bit in clocks:
                domain = clocks[bit]
                if (pins["CLK"] != wires[domain + "_clk"] or pins["ALOAD"] != wires[domain + "_rst_n"]
                        or not int(params["CLK_POLARITY"], 2) or int(params["ALOAD_POLARITY"], 2)
                        or pins["AD"][lane] != "0"):
                    raise ValueError(f"Unexpected clock or reset on {name}")
        del net["cells"][name]
    if ([drivers[b] for b in kept[6:]] != kept[4:8]
            or [drivers[b] for b in wires["u_gateway.src_q"]] != wires["synced"]):
        raise ValueError("Expected two IO samples followed by a direct PLIC sample")
    net["ports"] = {n: p for n, p in net["ports"].items() if p["direction"] == "input"}
    for name, bits, direction in (("kept", kept, "input"), ("other", other, "input"),
                                  ("next_values", [drivers[b] for b in kept], "output")):
        net["ports"][name] = {"direction": direction, "bits": bits}
        net["netnames"][name] = {"hide_name": 0, "bits": bits, "attributes": {}}
    return net


def prove(work, files):
    script = ("read_slang --top timer_irq --single-unit --ignore-assertions " + " ".join(files)
              + "; prep -top timer_irq -flatten; write_json flat.json")
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", script], cwd=work, check=True, timeout=30)
    net = cut(json.loads((work / "flat.json").read_bytes())["modules"]["timer_irq"])
    (work / "cut.json").write_text(json.dumps({"modules": {"timer_irq": net}}))
    result = subprocess.run(["yosys", "-Q", "-s", HERE / "prove.ys"], cwd=work,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False, timeout=30)
    (work / "proof.log").write_text(result.stdout)
    if "SAT proof finished - model found: FAIL!" in result.stdout:
        raise ValueError("Counterexample in the timer proof")
    result.check_returncode()
    if result.stdout.count("SAT proof finished - no model found: SUCCESS!") != 3:
        raise ValueError("Missing retention or test-write proof")
    print("Verified reset loads, the ten-bit induction step and two test-write steps.", flush=True)


def controls(work, files):
    source = Path(files[-1]).read_text()
    for name, original, fault, expected in (
        ("bypass", "reg_we && !reg_error", "!reg_error", "Counterexample"),
        ("reset", "RESVAL(1'b0)", "RESVAL(1'b1)", "Unexpected clock or reset"),
        ("lane", ".d_i(irq[1])", ".d_i(irq[0])", "Expected two IO samples"),
    ):
        folder = work / ("fault_" + name)
        folder.mkdir(exist_ok=True)
        mutant = folder / "timer_irq.sv"
        if source.count(original) != 1:
            raise ValueError(f"Missing mutation site for {name}")
        mutant.write_text(source.replace(original, fault))
        try:
            prove(folder, [*files[:-1], str(mutant)])
        except ValueError as error:
            if not str(error).startswith(expected):
                raise
        else:
            raise ValueError(f"Missed {name} fault")
    print("Rejected the write bypass, inverted reset value and duplicate lane.", flush=True)


def compare(work, binary, files):
    clocks = ("current_design timer_irq\nclock -name aon_clk -domain AON\n"
              "clock -name io_clk -domain IO\nclock -name plic_clk -domain PLIC\n")
    constraints = {
        "aon": "reset -name aon_rst_n -value 0 -async",
        "io": "reset -name io_rst_n -value 0 -async",
        "writes": "set_case_analysis -name reg_we -value 0",
    }
    for omit in (None, *constraints):
        folder = work / ("omit_" + omit if omit else "quiet")
        folder.mkdir(exist_ok=True)
        (folder / "mode.sgdc").write_text(clocks + "".join(v + "\n" for k, v in constraints.items() if k != omit))
        (folder / "cdc_report.json").unlink(missing_ok=True)
        result = subprocess.run([binary.resolve(), "cdc", "--top", "timer_irq", "--single-unit", *files,
                                 "--sgdc", "mode.sgdc", "--format", "json", "-q", "-o", "."],
                                cwd=folder, text=True, capture_output=True, check=False, timeout=30)
        if result.returncode not in range(1, 255):
            raise ValueError((omit, result.returncode, result.stderr))
        rows = json.loads((folder / "cdc_report.json").read_bytes())["crossings"]
        for name in labels():
            source = name.replace("top_earlgrey.u_aon_timer_aon.", "timer_irq.")
            row, = (r for r in rows if r["dest"] == "timer_irq.u_gateway.src_q" and r["source"] == source)
            if (row["rule"], row["category"], row.get("direct_capture")) != ("Ac_cdc01", "VIOLATION", True):
                raise ValueError((omit, name, "lost structural finding"))
            check = row.get("hold_check") or {}
            if omit is None:
                if check.get("status") != "proven" or not check.get("reset_invariant") or check.get("direct_diagnostic"):
                    raise ValueError((name, "missing default reset invariant"))
                if not mode(check, "timer_irq.reg_we", ("timer_irq.aon_rst_n", "timer_irq.io_rst_n")):
                    raise ValueError((name, "missing write or reset assumption"))
            elif check.get("status") == "proven":
                raise ValueError((name, "unexpected proof without " + omit))
    print("Verified two direct IRQ rows with and without each of the three mode assumptions.")


def run(work, binary):
    work.mkdir(parents=True, exist_ok=True)
    labels()
    files = inputs(work)
    prove(work, files)
    controls(work, files)
    subprocess.run(["iverilog", "-g2012", "-s", "replay", "-o", "sim", *files, HERE / "replay.sv"],
                   cwd=work, check=True, timeout=30)
    subprocess.run(["vvp", "sim"], cwd=work, check=True, timeout=30)
    if binary:
        compare(work, binary, files)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, help="Retain the local cuts, logs and optional reports")
    cli.add_argument("--svlens", type=Path, help="Check the default CDC report for the timer fixture")
    cli.add_argument("--report", type=Path, help="Also grade the two timer and 114 masked IRQ pairs in Earlgrey")
    args = cli.parse_args()
    if args.output:
        run(args.output.resolve(), args.svlens)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            run(Path(tmp), args.svlens)
    if args.report:
        grade(args.report)
