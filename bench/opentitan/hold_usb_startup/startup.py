"""Prove local USB startup windows and replay the resulting SAT witnesses."""

import argparse
import csv
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
SIGNALS = [
    "usb_tick",
    "sys_tick",
    "usb_reset_n",
    "sys_reset_n",
    "vbus",
    "bus_reset",
    "inactive",
    "first_q",
    "second_q",
    "history_q",
    "power_q",
    "link_state_q",
    "stage1",
    "stage2",
    "known_capture",
    "changed_capture",
    "late_capture",
]


def yosys(out, name, script, proofs):
    (out / f"{name}.ys").write_text(script)
    log = out / f"{name}.log"
    with log.open("w") as stream:
        subprocess.run(
            ["yosys", "-s", f"{name}.ys"],
            cwd=out,
            stdout=stream,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=90,
        )
    text = log.read_text()
    if text.count("SAT proof finished - no model found: SUCCESS!") != proofs:
        raise ValueError(f"Missing proof in {log}")
    return text


def read_vcd(path):
    """Read the binary signals from a Yosys SAT dump, including the reset sample."""
    ids, values, frames = {}, {}, {}
    time = None
    for line in path.read_text().splitlines():
        if line.startswith("$var "):
            _, _, _, key, name, *_ = line.split()
            name = name.lstrip("\\")
            if name in SIGNALS:
                ids[key] = name
        elif line.startswith("#"):
            time = int(line[1:])
        elif line and line[0] in "01xzb":
            bits, key = line[1:].split() if line[0] == "b" else (line[0], line[1:])
            if key in ids:
                if time is None or set(bits) - {"0", "1"}:
                    raise ValueError(f"Undefined {ids[key]} at {time} in {path}")
                values[ids[key]] = int(bits, 2)
                frames[time] = values.copy()
    if list(frames) != [0, *range(2, len(frames) + 1)] or set(values) != set(SIGNALS):
        raise ValueError(f"Incomplete Yosys timeline in {path}")
    return list(frames.values())


def schedule(row):
    order = "R" + row["order"] * 5
    ninth = [i for i, x in enumerate(order) if x == "U"][8]
    stop = order.index("S", ninth) + 1
    if stop != int(row["capture_step"]) or order[:stop].count("U") != int(row["usb_edges"]):
        raise ValueError(f"Unexpected schedule for {row['vcd']}")
    return order[:stop], ninth + 2


def verify_trace(row, trace):
    """Check every pre-edge state and the observation following the target capture."""
    order, after_nine = schedule(row)
    if len(trace) != len(order) + 1:
        raise ValueError(f"Incomplete witness for {row['vcd']}")
    first = second = history = power = link = stage1 = stage2 = 0
    sampled = dirty = False
    edges = 0
    for step, (event, sample) in enumerate(zip(order + "-", trace), 1):
        known = event == "S" and sampled
        expected = {
            "usb_reset_n": step != 1,
            "sys_reset_n": step != 1,
            "usb_tick": event == "U",
            "sys_tick": event == "S",
            "first_q": first,
            "second_q": second,
            "history_q": history,
            "power_q": power,
            "link_state_q": link,
            "stage1": stage1,
            "stage2": stage2,
            "known_capture": known,
            "changed_capture": known and link != stage1,
            "late_capture": known and (dirty or link != stage1),
        }
        if event == "U" and edges < 6:
            expected["vbus"] = edges < int(row["high_samples"])
        for key, value in expected.items():
            if sample.get(key) != value:
                raise ValueError(f"{row['vcd']} step {step}: unexpected {key}")
        if event == "U":
            edges += 1
            old_link = link
            if not power:
                link = 0
            elif link == 0:
                link = 1
            elif link == 1:
                link = 5 if sample["bus_reset"] else 2 if sample["inactive"] else 1
            else:
                raise ValueError("USB trace extends beyond the startup interval")
            dirty |= sampled and link != old_link
            history = ((history << 1) | second) & 63
            if history in (0, 63):
                power = second
            first, second = sample["vbus"], first
        elif event == "S":
            stage1, stage2 = link, stage1
            sampled, dirty = True, False
    if (
        trace[after_nine - 1]["link_state_q"] != int(row["after_usb9"], 2)
        or trace[-2]["stage1"]
        or not trace[-2]["known_capture"]
        or any(trace[-2][flag] != int(row[flag]) for flag in ("changed_capture", "late_capture"))
    ):
        raise ValueError(f"Witness disagrees with {row['vcd']} label")


def check(row, out):
    order, after_nine = schedule(row)
    n = len(order)
    args = [
        "sat -set-init-def -set-def-inputs -set usb_reset_n 1 -set sys_reset_n 1",
        "-set-at 1 usb_reset_n 0 -set-at 1 sys_reset_n 0 -set usb_tick 0 -set sys_tick 0",
    ]
    seen = 0
    for step, event in enumerate(order, start=1):
        if event == "U":
            seen += 1
            args.append(f"-set-at {step} usb_tick 1")
            if seen <= 6:
                args.append(f"-set-at {step} vbus {int(seen <= int(row['high_samples']))}")
            if seen == 9:
                prefix = " ".join(args)
        elif event == "S":
            args.append(f"-set-at {step} sys_tick 1")
    sat = " ".join(args)
    changed, late = int(row["changed_capture"]), int(row["late_capture"])
    link = int(row["after_usb9"], 2)
    vcd = out / row["vcd"]
    vcd.unlink(missing_ok=True)
    script = f"""read_verilog -sv -DORACLE "{HERE / "usb_startup.sv"}"
prep -top usb_startup
async2sync
opt -full
check -assert
{prefix} -seq {after_nine} -prove-skip {after_nine - 1} -prove link_state_q {link} -verify
{sat} -seq {n} -prove-skip {n - 1} -prove known_capture 1 -prove stage1 0 -prove changed_capture {changed} -prove late_capture {late} -verify
{sat} -seq {n + 1} -set-at {n} known_capture 1 -set-at {n} changed_capture {changed} -show {",".join(SIGNALS)} -dump_vcd {vcd.name}
"""
    if "SAT solving finished - model found:" not in yosys(out, vcd.stem, script, 2):
        raise ValueError(f"No witness for {vcd}")
    verify_trace(row, read_vcd(vcd))
    print(f"{vcd.name} verified at step {n}: late={late}, changed={changed}")


def check_extracted(out, folder):
    original = HERE.parent / "hold_usb_link" / "status.csv"
    if (folder / "status.csv").read_bytes() != original.read_bytes():
        raise ValueError("Unexpected source or receiver lanes in status.csv")
    timing = (folder / "timing.json").resolve()
    ports = json.loads(timing.read_bytes())["modules"]["timing_dut"]["ports"]
    width = len(ports["free_bits"]["bits"])
    script = f"""read_json "{timing}"
read_verilog -sv -D FREE_BITS={width} "{HERE / "extracted.sv"}"
prep -top extracted -flatten
setundef -anyseq
opt -full
check -assert
sat -set-def-inputs -prove ok 1 -verify
"""
    yosys(out, "extracted", script, 1)
    print("Extracted USB D inputs and status lanes verified")


def run(out, extracted=None):
    out.mkdir(parents=True, exist_ok=True)
    if extracted:
        check_extracted(out, extracted)
    with (HERE / "expected.csv").open() as table:
        rows = list(csv.DictReader(table))
    if len(rows) != 4 or {(r["order"], r["high_samples"]) for r in rows} != {
        (order, count) for order in ("USU", "UUS") for count in ("5", "6")
    }:
        raise ValueError("Missing startup control or positive case")
    for row in rows:
        check(row, out)


def crossing(rows):
    hits = [
        r for r in rows if r["source"] == "usb_startup.link_state_q" and r["dest"] == "usb_startup.stage1"
    ]
    if len(hits) != 1 or hits[0]["sync_type"] != "two_ff" or hits[0]["rule"] != "Ac_cdc04":
        raise ValueError("Expected one Ac_cdc04 link_state_q -> stage1 crossing")
    return hits[0]


def classify(rows, periodic):
    hold = crossing(rows).get("hold_check") or {}
    recheck = hold.get("periodic") or {}
    return (
        hold.get("status", "not_checked"),
        recheck.get("status", "not_checked") if periodic else "not_requested",
        len(hold.get("trace", [])),
    )


def low_control(work, clocks):
    # Five highs give a negative control at one capture only. Prove
    # permanent low separately, allowing arbitrary tick sequences.
    pinned = " ".join(f"-prove {name} 0" for name in (
        "first_q", "second_q", "history_q", "power_q", "link_state_q",
        "stage1", "stage2", "dirty", "changed_capture", "late_capture",
    ))
    script = f"""read_verilog -sv -DORACLE "{HERE / 'usb_startup.sv'}"
prep -top usb_startup
async2sync
opt -full
check -assert
sat -set-init-def -set-def-inputs -set usb_reset_n 1 -set sys_reset_n 1 -set-at 1 usb_reset_n 0 -set-at 1 sys_reset_n 0 -set vbus 0 -tempinduct -seq 3 -maxsteps 5 {pinned} -verify
"""
    if "Induction step proven: SUCCESS!" not in yosys(work, "low", script, 0):
        raise ValueError("Could not establish permanent-low source invariant")
    low = work / "low.sgdc"
    low.write_text(clocks.read_text() + "set_case_analysis -name vbus -value 0\n")
    return low.resolve()


def score(out, binary):
    # No startup schedule or expected label is supplied to this independent tool run.
    scores = []
    for mode in ("default", "periodic", "fixed_open", "direct", "fixed_probe", "direct_probe", "vbus_low"):
        work = out / mode
        work.mkdir(parents=True, exist_ok=True)
        sgdc = HERE / ("open.sgdc" if mode in ("fixed_open", "fixed_probe") else "clocks.sgdc")
        if mode == "vbus_low":
            sgdc = low_control(work, sgdc)
        cmd = [
            str(binary.resolve()),
            "cdc",
            "--top",
            "usb_startup",
            "--sgdc",
            str(sgdc),
            "--format",
            "json",
            "-o",
            ".",
            "--data-hold-vcd",
            "vcd",
            "-q",
        ]
        if mode != "default":
            cmd.append("--data-hold-periodic")
        if mode in ("direct", "direct_probe", "vbus_low"):
            cmd.extend(["-D", "DIRECT"])
        if mode in ("fixed_probe", "direct_probe", "vbus_low"):
            cmd.extend(["--data-hold-direct", "usb_startup.stage1"])
        subprocess.run([*cmd, str(HERE / "usb_startup.sv")], cwd=work, check=True, timeout=60)
        report = json.loads((work / "cdc_report.json").read_bytes())
        status, periodic, steps = classify(report["crossings"], mode != "default")
        row = crossing(report["crossings"])
        evidence = (row.get("hold_check") or {}).get("periodic") or {}
        edges = evidence.get("edges", "").translate(str.maketrans("SD", "US"))
        scores.append((mode, report["tool_version"], status, periodic, steps, edges))
        print(f"{mode}: data-hold={status}, periodic={periodic}, trace_steps={steps}, scheduled={edges}")
    with (out / "svlens.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(["mode", "tool_version", "data_hold", "periodic", "trace_steps", "periodic_usb_sys"])
        writer.writerows(scores)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--extracted", type=Path, help="Output directory from hold_usb_link/usb_link.py")
    parser.add_argument("--svlens", type=Path, help="Optional path to a local svlens executable")
    args = parser.parse_args()
    run(args.output, args.extracted)
    if args.svlens:
        score(args.output, args.svlens)


if __name__ == "__main__":
    main()
