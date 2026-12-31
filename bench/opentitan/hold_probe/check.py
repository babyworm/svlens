"""Replay the first SRAM acknowledgement and score delivery separately from data-hold."""

import argparse
import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def simulate(work, edge, ratio):
    subprocess.run(["iverilog", "-g2012", "-s", "replay", f"-Preplay.WRITE_EDGE={edge}",
                    f"-Preplay.RATIO={ratio}", "-o", "sim", HERE / "probe.sv", HERE / "replay.sv"],
                   cwd=work, check=True, timeout=20)
    result = subprocess.run(["vvp", "sim"], check=False, text=True, cwd=work, capture_output=True, timeout=20)
    if result.returncode:
        raise ValueError(f"OTP write edge {edge}, ratio {ratio}: {result.stdout}{result.stderr}")
    return tuple(map(int, result.stdout.split()))


def check_cone(work, cone, enables):
    # A lane-3 grant is SRAM MAIN. Leave the other inputs free in the prefix proof.
    miter = HERE.parent / "hold_kdi_response" / "miter.sv"
    commands = [f'read_json "{cone.resolve()}"', f'read_verilog -sv "{miter}"',
                "prep -top miter -flatten", "setundef -anyseq", "opt -full", "check -assert"]
    for enable, edge in sorted(enables):
        sat = "sat -set-init-def -set-def-inputs -set-at 1 gnt 8"
        commands.append(f"{sat} -seq {edge} -prove {enable} 0 -verify")
        commands.append(f"{sat} -seq {edge+1} -set-at {edge+1} {enable} 1 -set escalate 5 "
                        f"-set flash 1 -set sram 0 -set-at 1 flash 0 -set-at 1 sram 1 -show gnt,{enable}")
    log = subprocess.check_output(["yosys", "-Q", "-p", "\n".join(commands)], cwd=work, text=True, timeout=60)
    if (log.count("SAT proof finished - no model found: SUCCESS!") != len(enables)
            or log.count("SAT solving finished - model found:") != len(enables)):
        raise ValueError("Missing SRAM MAIN grant-to-write proof or first-write witness")
    print(f"Verified {len(enables)} grant-to-write bounds and first-write witnesses with Yosys.")


def compare(work, binary, edge, ratio, expected):
    (work / "clocks.sgdc").write_text(
        "current_design probe\nclock -name otp_clk -domain OTP -period 1\n"
        f"clock -name main_clk -domain MAIN -period {ratio}\nreset -name rst_n -value 0 -async\n")
    result = subprocess.run([binary.resolve(), "cdc", "--top", "probe", "-G", f"WRITE_EDGE={edge}",
                             "--sgdc", "clocks.sgdc", "--data-hold-periodic",
                             "--data-delivery", HERE / "delivery.yaml", "--format", "json", "-q",
                             "-o", ".", HERE / "probe.sv"], check=False, cwd=work,
                            capture_output=True, text=True, timeout=30)
    if result.returncode not in range(255):
        raise RuntimeError(result.stderr)
    rows = json.loads((work / "cdc_report.json").read_text())["crossings"]
    hold, = (r["hold_check"] for r in rows if r["source"] == "probe.payload"
             and r["dest"] == "probe.sample" and "hold_check" in r)
    delivery, = (r["delivery_check"] for r in rows if "delivery_check" in r)
    targets = ["violated" if count else "proven" for count in expected]
    observed = [hold["periodic"]["status"], delivery["status"]]
    if (hold["status"] != "violated" or targets != observed
            or (expected[1] and delivery.get("failure") != "mismatch")):
        raise ValueError((edge, ratio, targets, observed, hold["status"], delivery.get("failure")))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cone", type=Path, help="Trusted hold_kdi_response/dut.json")
    parser.add_argument("--svlens", type=Path, help="Compare the two periodic verdicts")
    args = parser.parse_args()
    with (HERE / "expected.csv").open() as f:
        labels = list(csv.DictReader(f))
    enables = {(row["enable"], int(row["write_edge"])) for row in labels}
    if len({row["id"] for row in labels}) != 6 or len(labels) != 6:
        raise ValueError("Expected six different scenarios")
    for row in labels:
        step, ticks = int(row["write_edge"]), int(row["otp_per_main"])
        counts = int(row["late_phases"]), int(row["mismatch_phases"])
        with tempfile.TemporaryDirectory() as tmp:
            actual = simulate(Path(tmp), step, ticks)
            if actual != counts:
                raise ValueError((row["id"], actual, counts))
            if args.svlens:
                compare(Path(tmp), args.svlens, step, ticks, counts)
    print(f"Verified {len(labels)} scenarios over {sum(int(r['otp_per_main']) for r in labels)} phase orders.")
    if args.cone:
        with tempfile.TemporaryDirectory() as tmp:
            check_cone(Path(tmp), args.cone, enables)
