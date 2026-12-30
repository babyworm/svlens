"""Independently check the conditional exclusion of Earlgrey CPU dump captures."""

import argparse
import csv
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_cpu_controls import extract
from bench.opentitan.hold_cpu_window import window
from bench.opentitan.hold_dm_idle import dm_idle
from bench.opentitan.hold_flash.flash import yosys
from bench.opentitan.hold_straps import straps
from bench.opentitan.hold_usb_link.usb_link import timeline


def read_results(out, names, log):
    outcomes = re.findall(
        r"SAT proof finished - (no model found: SUCCESS!|model found: FAIL!)", log
    )
    if len(names) != len(outcomes):
        raise ValueError("Missing or unexpected SAT query")
    rows = []
    for name, result in zip(names, outcomes):
        sat = result == "model found: FAIL!"
        trace = out / f"{name}.vcd"
        if trace.exists() != sat or (sat and not trace.stat().st_size):
            raise ValueError(f"Missing or stale witness for {name}")
        rows.append((name, "sat" if sat else "unsat"))
    return rows


def solve(out, group, names, commands):
    for name in names:
        (out / f"{name}.vcd").unlink(missing_ok=True)
    yosys(out, group, commands)
    return read_results(out, names, (out / f"{group}.log").read_text())


def queries(out, top, setup, cases, *, sequential=False):
    commands = [setup, f"prep -top {top} -flatten"]
    if sequential:
        commands.append("async2sync")
    commands.extend(["opt -full", "check -assert"])
    for name, query in cases.items():
        commands.append(f"sat -set-def-inputs {query} -show-ports -dump_vcd {name}.vcd")
    return solve(out, top, cases, "\n".join(commands) + "\n")


def check_power(out, regs, width):
    def state(changed=None, value=0):
        bits = sum(
            (value if name == changed else reset) << start
            for name, (start, _, reset) in regs.items()
        )
        return f"446'b{bits:0446b}"

    def data(name, lane=0):
        return f"d[{regs[name][0] + lane}]"

    with (out / "registers.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(
            ("signal", "first", "width", "reset", "q_port", "d_port", "offset")
        )
        for signal, (offset, size, initial) in regs.items():
            first = 2 if signal.startswith(extract.SLOW) else 0
            writer.writerow((signal, first, size, initial, "q", "d", offset))
        writer.writerow((extract.PING, 0, 8, 248, "ping_q", "ping_d", 0))

    reset = f"-set q {state()}"
    no_write = "-set power_we 0 -set alert_we 0"
    cold = f"{no_write} -set ping_q 248"
    setup = f"read_json power.json\nread_verilog -sv guards.sv\nchparam -set SIDE {width} power_step"
    return queries(
        out,
        "power_step",
        setup,
        {
            "power_init": f"{cold} {reset} -prove quiet 0",
            "ping_terminal": f"{no_write} {reset} -set ping_q 31 -prove quiet 0",
            "power_requests": (
                f"{no_write} {reset} -set ping_ok 1 -prove quiet 1 -prove ping_next_ok 1 "
                f"-prove d {state()}"
            ),
            "power_write": f"{reset} -set ping_q 248 -set power_we 1 -set alert_we 0 -prove {data(extract.HINT)} 0",
            "alert_write": f"{reset} -set ping_q 248 -set power_we 0 -set alert_we 1 -prove {data(extract.CLASS_A)} 0",
            "stale_fast": f"{cold} -set q {state(extract.FAST + '2.q_o', 1)} -prove req 0",
            "stale_slow": (
                f"{cold} -set q {state(extract.SLOW + '2.q_o', 1)} "
                f"-prove {data(extract.FAST + '1.q_o', 2)} 0"
            ),
            "stale_alert": f"{cold} -set q {state(extract.TIMER, 0b1000101101)} -prove {data(extract.SENDER)} 0",
        },
    )


def check_tap(out):
    boot = "-set scan 5 -set root_rst 1 -set state 5 -set sampled 0 -set q 0 -set continuous 0 -set pad 1"
    setup = "read_json taps.json\nread_verilog -sv miter.sv guards.sv"
    return queries(
        out,
        "selector_step",
        setup,
        {
            "cold_strap": f"{boot} -prove strap 0",
            "missing_strap": f"{boot} -prove strap 1",
            "selector_reset": "-set scan 5 -prove start_ok 1",
            "rv_tap_release": "-set scan 5 -set continuous 0 -set inv 1 -prove next_ok 1",
            "dft_resample": (
                "-set scan 5 -set state 8 -set q 3 -set continuous 1 -set pad 0 "
                "-set root_rst 1 -set debug 5 -prove next_ok 1"
            ),
            "scan_bypass": "-set scan 10 -set q 0 -set scan_rst 1 -prove loads[12:0] 0",
            "stale_selector": "-set scan 5 -set q 2 -set debug 10 -set pad 1 -prove loads[12:0] 0",
        },
    )


def check_dm(out):
    rows = []
    for name, tests in (
        ("request", ["request_valid", "stale_read", "stale_write"]),
        ("prove", ["ndm_no_request", "ndm_no_write"]),
        ("history", ["write3", "write2"]),
    ):
        rows.extend(solve(out, name, tests, (dm_idle.HERE / f"{name}.ys").read_text()))
    return rows


STEPS = 28
CAUSES = {"active_armed": 0, "ndm_capture": 0, "request_capture": 2, "hint_capture": 1}


def schedule(name):
    # One CPU_INFO_CTRL.EN write. The power and alert banks stay separate.
    return {
        "reg_we": [14],
        "main_open_i": range(3, 19 if CAUSES[name] else STEPS + 1),
        "ndm_i": [26] if name == "ndm_capture" else [],
        "reset_reqs_i": range(15, 28) if name == "request_capture" else [],
        "hint": range(15, 28) if name == "hint_capture" else [],
    }


def check_trace(path, name):
    mode = {"keep_main": "0", "quiet_ndm": "0" if name == "ndm_capture" else "1"}
    window.witness(path, STEPS, mode, name != "active_armed")
    signals = {s["name"]: s for s in json.loads(path.read_text())["signal"]}
    if (
        timeline(signals["cause"])[-1] != CAUSES[name]
        or not timeline(signals["ready"])[14]
    ):
        raise ValueError(f"Unexpected cause or missing armed Active sample for {name}")
    for pin, high in schedule(name).items():
        if timeline(signals[pin]) != [int(i in high) for i in range(1, STEPS + 1)]:
            raise ValueError(f"Unexpected {pin} history for {name}")


def check_window(out):
    cases = {}
    for name in CAUSES:
        pulses = []
        for pin, high in schedule(name).items():
            pulses.append(f"-set {pin} 0")
            pulses.extend(f"-set-at {step} {pin} 1" for step in high)
        # For capture controls, leave the last capture level unconstrained.
        target = (
            "-prove ready 0"
            if name == "active_armed"
            else f"-unset-at {STEPS} capture -prove capture 0"
        )
        (out / f"{name}.json").unlink(missing_ok=True)
        cases[name] = (
            f"-seq {STEPS} -set-init-def {' '.join(pulses)} -set reg_addr 24 -set reg_wdata 1 "
            f"-set reg_error 0 -set cpu_regwen_qs 1 -set-at 15 ready 1 -set capture 0 "
            f"-prove-skip {STEPS - 1} {target} -show {window.SHOW} -dump_json {name}.json"
        )
    setup = "read_json cpu.json\nread_verilog -sv -DORACLE window.sv"
    rows = queries(out, "cpu_window", setup, cases, sequential=True)
    for name in cases:
        check_trace(out / f"{name}.json", name)
    return rows


def publish(out, rows):
    with (HERE / "expected.csv").open() as stream:
        expected = [(r["query"], r["result"]) for r in csv.DictReader(stream)]
    with (out / "results.csv").open("w", newline="") as stream:
        csv.writer(stream, lineterminator="\n").writerows([("query", "result"), *rows])
    if rows != expected or dict(rows).get("receiver_capture") != "unsat":
        raise ValueError(
            f"Unexpected CPU control verdicts, compare {out / 'results.csv'} to expected.csv"
        )
    # The extractor checked this mapping against the incoming CPU dump bus.
    with (HERE.parent / "hold_crash_idle/lanes.csv").open() as stream:
        lanes = [r for r in csv.DictReader(stream) if r["source"]]
    with (out / "captures.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(
            stream, [*lanes[0], "profile", "capture", "data_hold"], lineterminator="\n"
        )
        writer.writeheader()
        for lane in lanes:
            writer.writerow(
                dict(
                    lane,
                    profile="cold_rv_tap",
                    capture="excluded",
                    data_hold="not_exercised",
                )
            )


def verify(out, regs, width):
    for source in (
        HERE / "guards.sv",
        window.HERE / "window.sv",
        dm_idle.HERE / "dm.sv",
        straps.HERE / "miter.sv",
    ):
        (out / source.name).write_bytes(source.read_bytes())
    results = check_power(out, regs, width)
    setup = "read_json cpu.json\nread_verilog -sv guards.sv"
    quiet = "-set hint 0 -set reset_reqs_i 0"
    results.extend(
        queries(
            out,
            "receiver_step",
            setup,
            {
                "power_progress": f"{quiet} -prove power_progress 1",
                "receiver_base": "-set ps 0 -set cause 3 -prove inv 1",
                "receiver_step": f"{quiet} -set ndm 0 -set inv 1 -prove next_inv 1",
                "receiver_capture": "-set inv 1 -prove capture 0 -prove dump 0",
                "stale_cause": f"{quiet} -set ndm 0 -set cause 2 -prove capture 0",
            },
        )
    )
    results.extend(check_tap(out))
    results.extend(check_dm(out))
    results.extend(check_window(out))
    publish(out, results)


def run(out, net):
    out.mkdir(parents=True, exist_ok=True)
    for name in ("captures.csv", "results.csv", "registers.csv"):
        (out / name).unlink(missing_ok=True)
    verify(out, *extract.generate(net, out))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument(
        "--net",
        required=True,
        type=Path,
        help="Trusted flattened Slang JSON of pinned Earlgrey",
    )
    cli.add_argument("--output", required=True, type=Path)
    args = cli.parse_args()
    run(args.output, args.net)
