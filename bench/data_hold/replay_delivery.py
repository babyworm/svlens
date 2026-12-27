"""Replay staged delivery counterexamples against the RTL, using actual clock periods."""

import argparse
import json
import math
import shutil
import subprocess
import tempfile
from pathlib import Path

if __package__:
    from . import score
else:
    import score

HERE = Path(__file__).resolve().parent


def edge_times(pa, pb, edges):
    # Sliding the first edge without crossing another edge leaves the order
    # unchanged. One half-gcd offset and all rotations cover this sweep.
    period = math.lcm(pa, pb)
    phase = math.gcd(pa, pb) // 2
    cycle = sorted([(t, "S") for t in range(0, period, pa)]
                   + [(t, "D") for t in range(phase, period, pb)])
    word = "".join(edge for _, edge in cycle)
    start = (word * (2 + len(edges) // len(word))).find(edges)
    if not edges or start < 0:
        raise ValueError(f"Impossible clock order {edges!r} for {pa}/{pb} ps")
    return [period * (i // len(cycle)) + cycle[i % len(cycle)][0] for i in range(start, start + len(edges))]


def witness(crossings, expected):
    matches = [r.get("delivery_check") for r in crossings if r.get("rule") == "Data_delivery"]
    if len(matches) != 1 or not isinstance(matches[0], dict):
        raise ValueError("Expected exactly one Data_delivery check")
    check = matches[0]
    if expected not in ("violated", "proven") or check.get("status") != expected:
        raise ValueError(f"Expected delivery {expected}, got {check.get('status')}")
    trace = check.get("trace", [])
    if not isinstance(trace, list) or bool(trace) != (expected == "violated"):
        raise ValueError("Only a violation should have a nonempty delivery trace")
    if trace and check.get("failure") != "mismatch":
        raise ValueError("Expected a stale capture, not an unrelated protocol failure")
    return trace


def check_samples(trace, samples):
    if len(trace) != len(samples):
        raise ValueError("Expected one RTL sample per trace step")
    pending = ""
    for i, step in enumerate(trace):
        sample = samples[i]
        accepted, taken, sent, received = sample.split()
        if (step["accept"] is not (accepted == "1") or step["take"] is not (taken == "1")
                or (step["sent"], step["received"], step["expected"]) != (sent, received, pending)):
            raise ValueError(f"Step {i} disagrees with RTL sample {sample}, outstanding {pending!r}")
        if accepted == "1":
            if pending:
                raise ValueError("Overwrite before stale capture")
            pending = sent
        if taken == "1":
            if not pending:
                raise ValueError("Capture without an offer")
            if received != pending:
                if i != len(trace) - 1:
                    raise ValueError("Trace continues after mismatch")
                return
            pending = ""
    raise ValueError("RTL did not reproduce a stale capture")


def build(tmp):
    subprocess.run(["verilator", "--binary", "--timing", "--trace", "-j", "4", "--top", "replay_delivery",
                    "--timescale", "1ps/1ps", HERE / "staged.sv", HERE / "replay_delivery.sv"],
                   cwd=tmp, check=True, stdout=subprocess.DEVNULL, timeout=120)
    return tmp / "obj_dir/Vreplay_delivery"


def replay(sim, work, row, trace, vcd):
    times = edge_times(int(row["period_a_ps"]), int(row["period_b_ps"]), "".join(s["edge"] for s in trace))
    high = int(row["ready"] == "high")
    previous = times[0] - 10
    with (work / "steps.txt").open("w") as f:
        print(len(trace), file=f)
        for i, step in enumerate(trace):
            t = times[i]
            inputs = step["inputs"]
            if inputs.keys() - {"staged.send", "staged.ready", "staged.d", "staged.rst_n"}:
                raise ValueError("Unknown staged input in delivery trace")
            if inputs.get("staged.rst_n", 1) != 1:
                raise ValueError("Reset must stay inactive during replay")
            if any(type(v) is not int or v not in (0, 1) for v in inputs.values()):
                raise ValueError("Expected binary input values")
            ready = inputs.get("staged.ready", high)
            if high and not ready:
                raise ValueError("Trace violates ready=1")
            print(t - previous, int(step["edge"] == "S"), inputs.get("staged.send", 0),
                  ready, inputs.get("staged.d", 0), file=f)
            previous = t
    args = [sim, "+waves"] if vcd else [sim]
    output = subprocess.check_output(args, cwd=work, text=True, timeout=15)
    check_samples(trace, [s[7:] for s in output.splitlines() if s.startswith("sample ")])
    if vcd:
        shutil.copyfile(work / "delivery.vcd", vcd / f"staged-{row['period_b_ps']}-{row['ready']}.vcd")


def analyze(binary, work, row):
    sgdc = work / "clocks.sgdc"
    clocks = ("current_design staged\nclock -name clk_a -period 10 -domain A\n"
              f"clock -name clk_b -period {int(row['period_b_ps']) / 1000} -domain B\n")
    if row["ready"] == "high":
        clocks += "set_case_analysis -name ready -value 1\n"
    sgdc.write_text(clocks)
    cmd = [binary, "cdc", "--top", "staged", "-G", "Early=1", HERE / "staged.sv",
           "--sgdc", sgdc, "--data-hold-periodic", "--data-delivery", HERE / "delivery.yaml",
           "--format", "json", "-o", work, "-q"]
    result = subprocess.run(cmd, text=True, capture_output=True, timeout=60, check=False)
    report = work / "cdc_report.json"
    if result.returncode not in range(255) or not report.is_file():
        raise RuntimeError(f"svlens failed for {work.name} (exit {result.returncode}): {result.stderr}")
    rows = json.loads(report.read_text())["crossings"]
    if score.verdicts(rows)[1] != row["data_hold"]:
        raise ValueError(f"Periodic data-hold disagrees with PDR for {work.name}")
    return witness(rows, row["delivery"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("svlens")
    parser.add_argument("--vcd-dir", type=Path)
    args = parser.parse_args()
    cases = score.read_labels(HERE / "sweep.csv")
    if args.vcd_dir:
        args.vcd_dir.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        sim = build(tmp)
        count = 0
        for row in cases:
            work = tmp / f"{row['period_b_ps']}-{row['ready']}"
            work.mkdir()
            trace = analyze(args.svlens, work, row)
            if trace:
                replay(sim, work, row, trace, args.vcd_dir)
                count += 1
        print(f"{len(cases)} cases agree with PDR, {count} delivery mismatches reproduced in RTL")


if __name__ == "__main__":
    main()
