# SPDX-License-Identifier: MIT
"""Check svlens logical capture events against a USB RTL divider in Icarus."""

import argparse
import csv
import json
import subprocess
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
STARTUP = HERE.parent / "hold_usb_startup"
IO_PERIOD = 10416666
USB_PERIOD = 20833333
FIRST_IO = 15000000
FIRST_USB = 12000000
EVENTS = ("source_edge", "dest_edge", "source_changed", "late_change", "capture", "hold_violation")
PINS = ("vbus", "bus_reset", "inactive", "active", "sof")
STATE = {"power_q", "first_q", "second_q", *(f"link_state_q[{n}]" for n in range(3)),
         *(f"history_q[{n}]" for n in range(5))}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def parent_edges(captures):
    if captures < 1:
        raise ValueError("A receiver edge is required")
    return 2 + 4 * (captures - 1)


@dataclass
class Witness:
    order: str
    pins: list[str]
    states: list[dict]


def check_parent(hold, frames, order, gates):
    """Derive each count from reset RTL. Do not use the reported counts as an oracle."""
    ticks = []
    previous = 0
    require(frames[0].get("parent_edges") == "0", "Missing parent count at reset")
    for i, edge in enumerate(order, 1):
        count = 0
        if edge == "D":
            total = parent_edges(len(ticks) + 1)
            count = total - previous
            previous = total
            ticks.append({"step": i, "parent_edges": count})
        bits = frames[10*i].get("parent_edges", "")
        require(bits and set(bits) <= {"0", "1"} and int(bits, 2) == count,
                f"Incorrect VCD parent count at step {i}")
    expected = {
        "side": "destination", "generated_clock": "usb_divider.clk_int", "generated_event": "posedge",
        "parent_clock": "usb_divider.sys_clk", "parent_event": "posedge", "reset": "usb_divider.sys_reset_n",
        "reset_active": 0, "state_bits": 3, "folded_gates": gates, "ticks": ticks,
    }
    meta = hold.get("divider_replay", {})
    for key, value in expected.items():
        require(meta.get(key) == value, f"Incorrect divider replay field {key}")


def read_steps(work, hold, gates=None):
    """Read the pre-edge inputs and post-edge states from svlens logical VCD pulses."""
    path = work / hold["vcd"]
    header, _, body = path.read_text().partition("$enddefinitions $end")
    ids = {}
    for line in header.splitlines():
        if line.startswith("$var "):
            _, _, _, key, raw, *_ = line.split()
            name = raw.lstrip("\\").split(".")[-1]
            require(key not in ids and name not in ids.values(), f"Ambiguous signal {raw}")
            ids[key] = name
    required = set(EVENTS) | set(PINS) | STATE | {"step"}
    require(required <= set(ids.values()), f"Incomplete signal list in {path}")
    count = len(hold["trace"])
    change = hold["vcd_change_step"]
    require(count == hold["vcd_capture_step"] and 0 < change < count, "Incorrect logical window")
    frames = {}
    values = {}
    for block in body.split("\n#")[1:]:
        stamp, *updates = block.splitlines()
        time = int(stamp)
        seen = set()
        for line in updates:
            if not line or line.startswith("$"):
                continue
            bits, key = line[1:].split() if line.startswith("b") else (line[0], line[1:])
            require(key in ids and key not in seen, f"Ambiguous VCD update {key} at {time}")
            seen.add(key)
            values[ids[key]] = bits
        require(time not in frames, f"Repeated VCD time {time}")
        frames[time] = values.copy()
    ticks = [v for i in range(1, count + 1) for v in (10*i-2, 10*i, 10*i+5)]
    require(list(frames) == [0, *ticks, 10*(count+1)], f"Incomplete VCD timeline in {path}")
    require(all(frames[0][k] == "0" for k in STATE), "Expected a reset start")
    pins, states, order = [], [], ""
    for i in range(1, count + 1):
        before, now, after = (frames[10*i+d] for d in (-2, 0, 5))
        kind = (now["source_edge"], now["dest_edge"])
        require(kind in (("1", "0"), ("0", "1")), f"Unexpected edge at {i}")
        require(int(now["step"], 2) == i and all(after[k] == "0" for k in EVENTS), f"Bad step {i}")
        require(all(now[k] == str(int(i == change)) for k in EVENTS[2:4]), f"Bad source change at {i}")
        require(all(now[k] == str(int(i == count)) for k in EVENTS[4:]), f"Bad capture at {i}")
        if kind[0] == "1":
            order += "S"
            # Unspecified inputs are completed with zero and checked against
            # the observed filter, FSM and both receiver stages in RTL.
            pins.append("".join(before[k] for k in PINS).replace("x", "0"))
            require(all(now[k] in ("0", "1") for k in STATE), "Missing source state")
            states.append(now)
        else:
            order += "D"
            require(before.get("sys_run", "1") in ("1", "x"), "Clock gate was held closed")
            if i != count:
                require(all(now[k] == before[k] for k in STATE), "Off-edge change in the USB source")
    require(order[change-1] == "S" and order[-1] == "D", "Markers on incorrect edges")
    require(len(pins) == 9 and all(set(p) <= {"0", "1"} for p in pins), "Wrong startup window")
    require(hold.get("edges", order) == order, "JSON and VCD disagree on the clock order")
    if gates is not None:
        check_parent(hold, frames, order, gates)
    window = hold["capture_window"]
    require(window["source_bit"].endswith("link_state_q[0]") and window["receiver_bit"].endswith("stage1[0]")
            and window["role"] == "copy", "Unexpected capture lane")
    previous = order[:-1].rfind("D") + 1
    require((window["change_step"], window["capture_step"], window["previous_clock_step"]) ==
            (change, count, previous or None), "JSON and VCD disagree on the capture window")
    return Witness(order, pins, states)


def find_hold(work):
    report = json.loads((work / "cdc_report.json").read_bytes())
    row, = (r for r in report["crossings"] if r["source"] == "usb_divider.u.link_state_q"
            and r["dest"] == "usb_divider.u.stage1" and r["rule"] == "Ac_cdc04")
    return row["hold_check"]


def analyze(binary, work, gates, effective):
    work.mkdir(parents=True, exist_ok=True)
    clocks = (STARTUP / "clocks.sgdc").read_text().replace("usb_startup", "usb_divider")
    require("41.666666" in clocks and "20.833333" in clocks, "Unexpected startup periods")
    if not effective:
        clocks = clocks.replace("41.666666", "10.416666")
    (work / "mode.sgdc").write_text(clocks)
    cmd = [str(binary.resolve()), "cdc", "--top", "usb_divider", "-D", "DIRECT", "-D", f"GATES={gates}",
           str(STARTUP / "usb_startup.sv"), str(HERE / "usb_divider.sv"),
           "--sgdc", "mode.sgdc", "--format", "json", "-q", "-o", ".", "--data-hold-vcd", "waves"]
    if effective:
        cmd += ["-D", "EFFECTIVE"]
    if not gates:
        cmd += ["--data-hold-direct", "usb_divider.u.stage1"]
        if effective:
            cmd.append("--data-hold-periodic")
    (work / "cdc_report.json").unlink(missing_ok=True)
    for old in (work / "waves").glob("hold-*.vcd"):
        old.unlink()
    with (work / "svlens.log").open("w") as log:
        subprocess.run(cmd, cwd=work, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
    return find_hold(work)


def check_states(witness, usb):
    for i, (state, (_, first, second, history, power, link)) in enumerate(zip(witness.states, usb)):
        observed = {"first_q": first, "second_q": second, "power_q": power}
        for name, word, width in (("history_q", history, 6), ("link_state_q", link, 3)):
            for bit in range(width):
                key = f"{name}[{bit}]"
                if key in state:
                    observed[key] = (word >> bit) & 1
        for key, value in observed.items():
            require(state[key] == str(value), f"USB {i+1} disagrees with VCD state {key}")


def simulate(folder, gates, mode, witness, periodic):
    work = folder / mode
    work.mkdir(exist_ok=True)
    target = FIRST_IO + IO_PERIOD * (parent_edges(periodic.order.count("D")) - 1)
    # Align the terminal receiver edge. One extra divided edge reads out FF2.
    passed = parent_edges(witness.order.count("D"))
    first, count = FIRST_IO, parent_edges(periodic.order.count("D") + 1)
    if mode == "expanded":
        first, count = target - IO_PERIOD * (passed - 1), passed + 4
    if mode == "one_edge":
        first, count = target, 1
    gate = int(mode != "closed")
    samples = witness.pins + ["00000", "00000"]
    if mode == "short":
        samples[5] = "0" + samples[5][1:]
    (work / "stimulus.bin").write_text("\n".join(samples) + "\n")
    cmd = ["vvp", "../sim", f"+FIRST={first}", f"+COUNT={count}", f"+GATE={gate}"]
    (work / "rtl.vcd").unlink(missing_ok=True)
    with (work / "vvp.log").open("w") as log:
        subprocess.run(cmd, cwd=work, check=True, stdout=log, stderr=subprocess.STDOUT, timeout=30)
    events = {key: [] for key in "RPUDLAB"}
    for line in (work / "vvp.log").read_text().splitlines():
        name, *args = line.split()
        if name in events:
            events[name].append(tuple(map(int, args)))
    require((work / "rtl.vcd").stat().st_size, f"Missing waveform in {work}")
    require(events["R"] == [(1000000, 0, 0, 0, 0, 0, 0), (8000000, 1, 0, 0, 0, 0, 0)],
            f"Incorrect reset in {work}")
    require(events["P"] == [(first + IO_PERIOD*(i-1), i%2, (i//2)%2, (i//2)%2 * gate)
                            for i in range(1, count+1)], f"Unexpected divider in {work}")
    usb = events["U"]
    require([v[0] for v in usb] == [FIRST_USB+i*USB_PERIOD for i in range(11)], "Wrong USB clock")
    if mode != "short":
        check_states(witness, usb)
    previous, observed = None, []
    for t, *_ in usb:
        if t <= target:
            observed.append((t, "S"))
    passed_times = [t for t, *_ in events["P"][1::4]] if gate else []
    require([e[0] for e in events["D"]] == passed_times, f"Wrong receiver edge order in {work}")
    ff1 = 0
    for t, link, a, b in events["D"]:
        expected_link = next(u[-1] for u in reversed(usb) if u[0] < t)
        require((link, a, b) == (expected_link, expected_link, ff1), f"Incorrect receiver sample at {t}")
        ff1 = link
        if t < target:
            previous = t
        if t <= target:
            observed.append((t, "D"))

    def changed(key):
        if not events[key]:
            return None
        require(len(events[key]) == 1 and events[key][0][1] == 1, f"Unexpected {key} transitions")
        return events[key][0][0]

    return {"gates": gates, "mode": mode, "observed": "".join(v for _, v in sorted(observed)),
            "previous_fs": previous, "change_fs": changed("L"), "stage1_fs": changed("A"),
            "stage2_fs": changed("B")}


def run(out, binary, require_generated=False):
    with (HERE / "expected.csv").open() as f:
        labels = {r["mode"]: r for r in csv.DictReader(f)}
    # Reuse the early USU schedule from the independent Yosys startup proof.
    with (STARTUP / "expected.csv").open() as f:
        oracle = {int(r["high_samples"]): r for r in csv.DictReader(f) if r["phase"] == "early"}
    periodic = None
    rows = []
    (out / "results.csv").unlink(missing_ok=True)
    for gates in range(3):
        folder = out / f"gates{gates}"
        effective, divided = folder / "effective", folder / "divided"
        cut = analyze(binary, effective, gates, True)
        require(cut["status"] == "violated", "No effective-edge startup candidate")
        free = read_steps(effective, cut)
        if not gates:
            fixed = cut["periodic"]
            require(fixed["status"] == "violated" and not fixed["original_order_possible"],
                    "Expected a different continuous clock order")
            periodic = read_steps(effective, fixed)
        if periodic is None:
            raise ValueError("Missing ungated reference")
        require(free.pins == periodic.pins, "The two clock schedules use different USB stimuli")
        require(free.order == labels["expanded"]["observed"], "Unexpected free-clock order")
        require(periodic.order == labels["continuous"]["observed"], "Unexpected periodic order")
        full = analyze(binary, divided, gates, False)
        if full["status"] == "violated":
            free = read_steps(divided, full, gates)
            require(free.order == labels["expanded"]["observed"], "Different generated-clock order")
            require(free.pins == periodic.pins, "The divider uses different USB stimuli")
        else:
            require(not require_generated and full["status"] == "unproven" and not full.get("vcd")
                    and not full.get("trace") and full.get("clock_replay", {}).get("kind") == "internal_clock",
                    f"Unexpected divided-clock result in {divided}")
        cmd = ["iverilog", "-g2012", "-DDIRECT", f"-DGATES={gates}", "-s", "rtl_replay", "-o", "sim",
               str(STARTUP / "usb_startup.sv"), str(HERE / "usb_divider.sv"), str(HERE / "rtl_replay.sv")]
        subprocess.run(cmd, cwd=folder, check=True, timeout=30)
        for mode in ("one_edge", "expanded", "continuous", "short", "closed"):
            if not gates and mode == "closed":
                continue
            witness = periodic if mode in ("continuous", "short") else free
            result = simulate(folder, gates, mode, witness, periodic)
            for k, expected in labels[mode].items():
                require(result[k] == (int(expected) if expected.isdigit() else expected or None),
                        f"Unexpected {k} in {result}")
            if mode in ("continuous", "short"):
                high = sum(int(s[0]) for s in witness.pins[:6]) - int(mode == "short")
                ref = oracle[high]
                order = result["observed"].translate(str.maketrans("SD", "US"))
                require(order == (ref["order"] * 5)[:int(ref["capture_step"]) - 1]
                        and int(result["change_fs"] is not None) == int(ref["late_capture"])
                        and int(result["stage1_fs"] is not None) == int(ref["changed_capture"]),
                        "Disagreement with the independent startup label")
            result["witness"] = ("periodic" if mode in ("continuous", "short") else
                                 "divided" if full["status"] == "violated" else "effective")
            result["divided_status"] = full["status"]
            rows.append(result)
    with (out / "results.csv").open("w") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--svlens", type=Path, required=True)
    parser.add_argument("--require-generated", action="store_true")
    opts = parser.parse_args()
    result = run(opts.output, opts.svlens, opts.require_generated)
    print(f"{len(result)} Icarus traces matched. See {opts.output / 'results.csv'}")
