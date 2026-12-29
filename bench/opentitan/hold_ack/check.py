"""Differential Flash ACK checks. The replay oracle never reads svlens output."""

import argparse
import csv
import json
import subprocess
import tempfile
from pathlib import Path

import pinned

HERE = Path(__file__).resolve().parent


def simulate(work, case, files):
    params = [f"-Preplay.{p.upper()}={case[p]}" for p in ("complete", "healthy")]
    params.append("-Preplay.INIT=" + str(int(case["init"], 2)))
    inputs = ["-DPINNED", *files] if files else []
    subprocess.run(["iverilog", "-g2012", "-s", "replay", *params, "-o", "sim", *inputs,
                    HERE / "ack.sv", HERE / "replay.sv"], cwd=work, check=True, timeout=20)
    result = subprocess.run(["vvp", "sim"], text=True, cwd=work, capture_output=True, check=False, timeout=20)
    expected = f"orders {case['late_orders']} {case['source_retained']}"
    if result.returncode or expected not in result.stdout.splitlines():
        raise ValueError((case["id"], expected, result.stdout, result.stderr))


def compare(work, binary, case, files):
    top = "ack_original" if files else "ack_probe"
    first = pinned.STAGES + ".u_sync_1.q_o" if files else "first_q"
    dest = f"{top}.{first}"
    params = ["-G", "COMPLETE=" + case["complete"], "-G", "HEALTHY=" + case["healthy"]]
    if not files:
        params.extend(["-G", "INIT=" + str(int(case["init"], 2))])
    (work / "clocks.sgdc").write_text(
        f"current_design {top}\nclock -name main_clk -domain MAIN -period 1\n"
        "clock -name io_clk -domain IO -period 4\nreset -name rst_n -value 0 -async\n")
    cmd = [binary, "cdc", "--top", top, "--single-unit", "--sgdc", "clocks.sgdc", *params,
           "--data-hold-direct", dest, "--data-hold-periodic", "--data-hold-vcd", "waves",
           "--format", "json", "-q", "-o", "report", *(files or [HERE / "ack.sv"])]
    result = subprocess.run(cmd, cwd=work, text=True, capture_output=True, check=False, timeout=30)
    if result.returncode:
        raise ValueError((top, case["id"], result.stderr))
    rows = json.loads((work / "report/cdc_report.json").read_text())["crossings"]
    row, = (r for r in rows if r["source"] == f"{top}.rma_ack_q" and r["dest"] == dest)
    hold = row.get("hold_check", {})
    observed = (row["rule"], row["category"], row["sync_type"], row.get("direct_capture", False))
    if observed != ("Ac_cdc04", "CAUTION", "two_ff", True):
        return f"{top} {case['id']} {observed}, data-hold {hold.get('status', 'missing')}"
    if case["source_retained"] == "1":
        if hold.get("status") != "proven" or not hold.get("reset_invariant"):
            return f"{top} {case['id']} missing reset invariant"
    else:
        if not hold.get("direct_diagnostic"):
            return f"{top} {case['id']} missing direct diagnostic"
        for model, check in (("free", hold), ("periodic", hold.get("periodic", {}))):
            window = check.get("capture_window", {})
            if (check.get("status") != "violated" or window.get("role") != "copy"
                    or not window.get("source_bit", "").startswith("rma_ack_q[")
                    or not window.get("receiver_bit", "").startswith(first + "[")
                    or not (work / check.get("vcd", "")).is_file()):
                return f"{top} {case['id']} missing {model} direct-copy witness"
    return None


def run(binary, original, root=HERE.parent):
    with (HERE / "expected.csv").open() as f:
        cases = list(csv.DictReader(f))
    if len(cases) != 7 or len({c["id"] for c in cases}) != 7:
        raise ValueError("Expected seven unique cases")
    errors = []
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        paths = pinned.prepare(base, root) if original else []
        if original:
            pinned.check_chain(base, paths)
            subprocess.run(["iverilog", "-g2012", "-s", "skew", "-o", "sim", *paths, HERE / "skew.sv"],
                           cwd=base, check=True, timeout=20)
            subprocess.run(["vvp", "sim"], cwd=base, check=True, timeout=20)
        for case in cases:
            files = paths if case["init"] == "0101" else []
            simulate(base, case, files)
            if binary:
                for inputs in ([[], files] if files else [[]]):
                    with tempfile.TemporaryDirectory(dir=base) as out:
                        failure = compare(Path(out), binary.resolve(), case, inputs)
                        if failure:
                            errors.append(failure)
    print(f"Simulated {len(cases)} ACK scenarios and {5*len(cases)} clock orders.")
    if errors:
        raise SystemExit("\n".join(errors))
    if binary:
        print("svlens matched the ACK chain and data-hold labels.")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--svlens", type=Path, help="Grade the CLI against the fixed labels")
    cli.add_argument("--pinned", action="store_true", help="Compare against the pinned OpenTitan control cut")
    args = cli.parse_args()
    run(args.svlens, args.pinned)
