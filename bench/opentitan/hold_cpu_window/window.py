"""Check CPU dump guard reachability independently of the CDC result."""

import argparse
import csv
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_cpu_window.extract import generate
from bench.opentitan.hold_usb_link.usb_link import timeline

SHOW = "rst_n,ready,capture,dump,armed,first,gate2,ndm,ndm2,ps,cause,status,low"


def constraints(row):
    text = (
        "current_design cpu_window\nclock -name clk_a -domain MAIN\n"
        "clock -name clk_b -domain IO\nreset -name rst_n -value 0 -async\n"
    )
    if row["keep_main"] == "1":
        text += "set_case_analysis -name main_open_i -value 1\n"
    if row["quiet_ndm"] == "1":
        text += "set_case_analysis -name ndm_i -value 0\n"
    return text


def observation(rows):
    matches = [r for r in rows if r["source"] == "cpu_window.tx" and r["dest"] == "cpu_window.slots"]
    if len(matches) != 1:
        raise ValueError("Expected one synthetic payload crossing")
    hold = matches[0].get("hold_check") or {}
    if hold.get("status") == "proven":
        for name in ("receiver_invariant", "mode_masked", "source_invariant"):
            if hold.get(name):
                return name
        # The oracle never establishes a successful transfer.
        return "review_proof_scope"
    return hold.get("status", "not_checked")


def command(out, name, cmd):
    log = out / f"{name}.log"
    with log.open("w") as stream:
        subprocess.run(cmd, cwd=out, stdout=stream, stderr=subprocess.STDOUT, check=True, timeout=90)
    return log.read_text()


def witness(path, steps, row, capture):
    trace = {
        s["name"]: timeline(s) for s in json.loads(path.read_text())["signal"] if s["name"] in SHOW.split(",")
    }
    if set(trace) != set(SHOW.split(",")) or any(len(v) != steps for v in trace.values()):
        raise ValueError(f"Incomplete trace {path}")
    if (
        trace["gate2"][0]
        or trace["cause"][0] != 3
        or trace["armed"][0]
        or not trace["first"][0]
        or trace["status"][0]
        or trace["ps"][0]
        or not trace["low"][0]
    ):
        raise ValueError("Incorrect power, clock or local reset state")
    for step in range(steps):
        s = {k: v[step] for k, v in trace.items()}
        request = s["cause"] in (1, 2) or (s["cause"] == 0 and s["ndm2"])
        if (
            s["rst_n"] != (step != 0)
            or (row["keep_main"] == "1" and s["gate2"] != (step != 0))
            or (row["quiet_ndm"] == "1" and s["ndm"])
            or s["dump"] != (not s["first"] and request)
            or s["capture"] != (s["dump"] and s["armed"])
            or s["capture"] != (capture and step == steps - 1)
            or s["ready"]
            != (
                s["ps"] == 8
                and not s["cause"]
                and s["status"]
                and not s["low"]
                and s["armed"]
                and not s["first"]
            )
        ):
            raise ValueError(f"Invalid CPU guard at step {step + 1} in {path}")
    if not capture and not trace["ready"][-1]:
        raise ValueError("Capture is closed without reaching an armed, active controller")
    if (
        capture
        and row["quiet_ndm"] == "1"
        and not (
            any(a and not b for a, b in zip(trace["gate2"], trace["gate2"][1:]))
            and trace["cause"][-1] in (1, 2)
        )
    ):
        raise ValueError("Expected a power-manager dump with NDM idle")
    if (
        capture
        and row["quiet_ndm"] == "0"
        and not (trace["cause"][-1] == 0 and trace["ndm2"][-1] and trace["ndm"][-3])
    ):
        raise ValueError("Expected NDM through two local stages")
    return trace["capture"].index(1) + 1 if capture else None


def verify(out, row):
    step = int(row["first_capture_step"] or 0)
    keep, quiet = row["keep_main"], row["quiet_ndm"]
    for name in ("ready.json", "ready.vcd", "capture.json", "capture.vcd", "window.aig"):
        (out / name).unlink(missing_ok=True)
    sat = "sat -set-init-def -set-def-inputs"
    commands = [
        "read_json ../cone.json",
        "read_verilog -sv -DORACLE ../window.sv",
        f"chparam -set KEEP_MAIN {keep} -set QUIET_NDM {quiet} cpu_window",
        "prep -top cpu_window -flatten",
        "async2sync",
        "opt -full",
        "check -assert",
        f"{sat} -seq 21 -set-at 21 ready 1 -set capture 0 -show {SHOW} -dump_json ready.json -dump_vcd ready.vcd",
    ]
    if step:
        commands.extend(
            [
                f"{sat} -seq {step - 1} -prove capture 0 -verify",
                f"{sat} -seq {step} -set-at {step} capture 1 -show {SHOW} -dump_json capture.json -dump_vcd capture.vcd",
            ]
        )
    commands.extend(
        ["techmap", "opt -full", "dffunmap", "aigmap", "opt_clean", "write_aiger -zinit window.aig"]
    )
    (out / "verify.ys").write_text("\n".join(commands) + "\n")
    log = command(out, "verify", ["yosys", "-Q", "-s", "verify.ys"])
    if log.count("SAT solving finished - model found:") != 1 + bool(step) or log.count(
        "SAT proof finished - no model found: SUCCESS!"
    ) != bool(step):
        raise ValueError(f"Missing SAT evidence in {out}")
    witness(out / "ready.json", 21, row, False)
    first_capture = witness(out / "capture.json", step, row, True) if step else None
    # The only primary output in the oracle is the active-high capture input.
    proof = command(out, "pdr", ["yosys-abc", "-c", "read_aiger window.aig; pdr"])
    expected = "was asserted in frame" if step else "Property proved."
    if expected not in proof or row["capture_reachable"] != str(int(bool(step))):
        raise ValueError(f"Unexpected PDR result in {out}")
    print(
        f"{row['profile']}: armed and active reachable, capture "
        + (f"first reachable at step {step}" if step else "unreachable")
    )
    return row["profile"], keep, quiet, int(first_capture is not None), first_capture


def compare(out, rows, svlens):
    (out / "emit.ys").write_text(
        "read_json cone.json\nhierarchy -check -top dut\nopt\n"
        "write_verilog -noattr -nodec -simple-lhs cone.v\n"
    )
    command(out, "emit", ["yosys", "-Q", "-s", "emit.ys"])
    scores = []
    for row in rows:
        work = out / row["profile"]
        (work / "mode.sgdc").write_text(constraints(row))
        cmd = [
            str(svlens.resolve()),
            "cdc",
            "--top",
            "cpu_window",
            "../window.sv",
            "../cone.v",
            "--sgdc",
            "mode.sgdc",
            "--format",
            "json",
            "-o",
            ".",
            "-q",
            "--data-hold-vcd",
            "vcd",
        ]
        report_path = work / "cdc_report.json"
        report_path.unlink(missing_ok=True)
        result = subprocess.run(cmd, cwd=work, capture_output=True, text=True, check=False, timeout=60)
        if result.returncode not in range(255) or not report_path.is_file():
            raise RuntimeError(result.stdout + result.stderr)
        report = json.loads(report_path.read_text())
        status = observation(report["crossings"])
        scores.append((row["profile"], report["tool_version"], status))
        print(f"{row['profile']}: synthetic payload {status}")
    with (out / "svlens.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["profile", "tool_version", "synthetic_payload_observation"])
        writer.writerows(scores)


def run(out, net=None, cut=None, svlens=None):
    out.mkdir(parents=True, exist_ok=True)
    for name in ("results.csv", "svlens.csv"):
        (out / name).unlink(missing_ok=True)
    if cut is None:
        generate(out, net)
    elif cut.resolve() != (out / "cone.json").resolve():
        (out / "cone.json").write_bytes(cut.read_bytes())
    (out / "window.sv").write_bytes((HERE / "window.sv").read_bytes())
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 4 or {(r["keep_main"], r["quiet_ndm"]) for r in rows} != {
        (a, b) for a in "01" for b in "01"
    }:
        raise ValueError("Expected four distinct MAIN and NDM controls")
    results = []
    for row in rows:
        folder = out / row["profile"]
        folder.mkdir(exist_ok=True)
        results.append(verify(folder, row))
    with (out / "results.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(["profile", "keep_main", "quiet_ndm", "capture_reachable", "first_capture_step"])
        writer.writerows(results)
    if svlens:
        compare(out, rows, svlens)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    inputs = parser.add_mutually_exclusive_group()
    inputs.add_argument("--net", type=Path, help="Trusted flattened Earlgrey Yosys JSON")
    inputs.add_argument("--cut", type=Path, help="Trusted cone.json from a previous extraction")
    parser.add_argument("--svlens", type=Path, help="Optional svlens binary for the synthetic payload")
    args = parser.parse_args()
    run(args.output, args.net, args.cut, args.svlens)
