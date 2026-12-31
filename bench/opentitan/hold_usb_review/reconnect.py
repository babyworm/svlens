"""Check USB reconnect after an arbitrary operating history on Earlgrey D pins."""

import argparse
import csv
import hashlib
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, TOP, index, yosys
from bench.opentitan.hold_usb_idle import usb_idle
from bench.opentitan.hold_usb_idle.usb_idle import require
from bench.opentitan.hold_usb_link import usb_link
from bench.opentitan.pinmux_outputs.grade import read_report

INPUTS = ("usb_tick", "sys_tick", "vbus")
STATE = ("first_q", "second_q", "history_q", "power_q", "link_q", "status1_q", "status2_q")
CHECKS = ("late", "changed")
MONITORS = ("seen", "dirty", "n", "due", "sampled_zero")


def labels():
    with (HERE / "expected.csv").open() as f:
        yield from csv.DictReader(f)


def schedule(row):
    lo, hi, a, b = (int(row[k]) for k in ("lows", "highs", "first", "next"))
    order = row["order"]
    require(min(lo, hi) > 0 and 0 < a < b and order in ("after", "with", "periodic"), "Invalid sample order")
    ticks = []
    for n in range(1, b + 1):
        same = n == b and order == "with"
        ticks.append((1, int(same), int(lo < n <= lo + hi)))
        if order == "periodic":
            require(a == b - 2 and b % 2 == 0, "Invalid 2:1 sample phase")
            if n % 2 == 0:
                ticks.append((0, 1, 0))
        elif not same and n in (a, b):
            ticks.append((0, 1, 0))
    return ticks


def check_dio(top):
    """Require the full pad-to-VBUS path to be wires and buffers."""
    drivers = index(top)
    bit, = top["netnames"]["u_usbdev.cio_sense_i"]["bits"]
    seen = set()
    while drivers.get(bit):
        _, cell, lane = drivers[bit]
        require(bit not in seen and cell["type"] == "$buf", "Unexpected VBUS pinmux")
        seen.add(bit)
        bit = cell["connections"]["A"][lane]
    require(bit not in drivers and bit == top["ports"]["dio_in_i"]["bits"][13], "Wrong VBUS pin")


def extract(out):
    files = FILELIST.read_text().splitlines()
    for folder in (HERE, usb_idle.HERE):
        for row in (folder / "sources.sha256").read_text().splitlines():
            digest, suffix = row.split()
            path, = [Path(f) for f in files if f.endswith("/" + suffix)]
            require(hashlib.sha256(path.read_bytes()).hexdigest() == digest, f"Unexpected RTL {suffix}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        (work / "top.f").write_text(FILELIST.read_text())
        yosys(work, "elab", f"read_slang --top {TOP} --single-unit --ignore-assertions -F top.f\n"
              "flatten\nwrite_json -noscopeinfo net.json\n")
        top = json.loads((work / "net.json").read_bytes())["modules"][TOP]
        check_dio(top)
        dut, _, _ = usb_link.extract(top)
    (out / "dut.json").write_text(json.dumps({"modules": {"dut": dut}}))


def replay(out, name, ticks, expected):
    waves = json.loads((out / f"{name}.json").read_text())["signal"]
    data = {w["name"]: usb_link.timeline(w) for w in waves}
    require((out / f"{name}.vcd").stat().st_size > 0, "Missing VCD")
    require(all(len(v) == len(ticks) + 1 for v in data.values()), f"Wrong length in {name}")
    seen = dirty = False
    for i, tick in enumerate(ticks):
        where = f"{name} sample {i + 1}"
        require(tuple(data[k][i] for k in INPUTS) == tick, f"Wrong inputs at {where}")
        require((data["seen"][i], data["dirty"][i]) == (seen, dirty), f"Wrong data-hold history at {where}")
        u, s, v = tick
        f, g, hist, power, link, old, older = (data[k][i] for k in STATE)
        nxt = data["link_d"][i]
        legal = nxt <= 5 and (not nxt if not power else link > 5 or nxt != 0)
        require(legal and (not power or link or nxt == 1), f"Bad FSM at {where}")
        change = bool(u and link != nxt)
        late = s and seen and (dirty or change)
        changed = s and seen and old != link
        require((data["late"][i], data["changed"][i]) == (late, changed), f"Bad flags at {where}")
        if s:
            seen = True
            older, old = old, link
        dirty = (not s and dirty) or change
        if u:
            hist = (hist * 2 + g) % 64
            power = g if hist in (0, 63) else power
            f, g, link = v, f, nxt
        require(tuple(data[k][i + 1] for k in STATE) == (f, g, hist, power, link, old, older),
                f"Bad Q update at {where}")
    require(tuple(data[k][-2] for k in CHECKS) == expected, f"Wrong outcome in {name}")
    return tuple(data[k][0] for k in STATE)


def prove(out):
    dut = json.loads((out / "dut.json").read_text())["modules"]["dut"]
    width = len(dut["ports"]["free_bits"]["bits"])
    (out / "reconnect.sv").write_bytes((HERE / "reconnect.sv").read_bytes())
    setup = ["read_json dut.json", f"read_verilog -sv -D FREE_BITS={width} reconnect.sv",
             "prep -top reconnect -flatten", "setundef -anyseq", "opt -full", "check -assert"]
    sat = "sat -set-init-def -set-def-inputs"
    induction = "sat -seq 1 -set prefix_ok 1 -prove invariant 1 -tempinduct -maxsteps 3 -verify"
    yosys(out, "proof", "\n".join(setup + [f"{sat} -seq 1 -prove relations 1 -verify", induction]) + "\n")
    log = (out / "proof.log").read_text()
    require("SAT proof finished - no model found: SUCCESS!" in log and "Induction step proven: SUCCESS!" in log,
            "Missing D-pin or induction proof")

    commands = setup[:]
    checks = []
    show = "".join(" -show " + k for k in (*INPUTS, *STATE, "link_d", *CHECKS, *MONITORS))
    for row in labels():
        tag = row["name"]
        ticks = schedule(row)
        stop = len(ticks)
        query = sat
        for i, tick in enumerate(ticks, 1):
            query += "".join(f" -set-at {i} {k} {v}" for k, v in zip(INPUTS, tick, strict=True))
        if row["late"] == row["changed"] == "both":
            # Allow just one initial FF to differ. Hold all other inputs
            # and the other tracked Q values identical in the two traces.
            query += " -set free_bits 0 -set clear 0 -set link_reset_o 0 -set address_q 0"
            query += " -set sync1_q 0 -set sync2_q 0 -set delay_q 0"
            query += " -set-init second_q 1 -set-init history_q 63 -set-init power_q 1 -set-init link_q 1"
            query += " -set-init status1_q 0 -set-init status2_q 0"
            outcomes = [(0, 0), (1, 1)]
        else:
            outcomes = [tuple(int(row[k]) for k in CHECKS)]
        for values in outcomes:
            name = tag if len(outcomes) == 1 else tag + "_" + str(values[0])
            fixed = query
            if len(outcomes) > 1:
                start = int(row["first_q_for_quiet"]) ^ values[0]
                fixed += f" -set-init first_q {start}"
            proof = "".join(f" -prove {k} {v}" for k, v in zip(CHECKS, values, strict=True))
            commands.append(f"{fixed} -seq {stop} -prove-skip {stop - 1}{proof} -verify")
            ends = "".join(f" -set-at {stop} {k} {v}" for k, v in zip(CHECKS, values, strict=True))
            ends += "".join(f" -set-at {stop + 1} {k} 0" for k in INPUTS)
            commands.append(f"{fixed} -seq {stop + 1}{ends}{show} -dump_json {name}.json -dump_vcd {name}.vcd")
            checks.append((name, ticks, values))
    yosys(out, "windows", "\n".join(commands) + "\n")
    log = (out / "windows.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == len(checks) and
            log.count("SAT solving finished - model found:") == len(checks), "Unproven or unreachable window")
    initial = {name: replay(out, name, ticks, values) for name, ticks, values in checks}
    for tag in ("early", "short_low"):
        low, high = initial[tag + "_0"], initial[tag + "_1"]
        require(low[0] != high[0] and low[1:] == high[1:], f"Expected only first_q to differ in {tag}")
    print(f"D-pin equations and temporal induction passed. {len(checks)} outcomes proved and replayed.")


def compare(rows):
    """Match this transfer, retaining the tool verdict independently of the conditional proof."""
    prefix = TOP + "." + usb_idle.ROOT
    source, dest = prefix + usb_link.LINK + "link_state_q", prefix + usb_link.STATUS
    hits = [row for row in rows if row["source"] == source and row["dest"] == dest]
    require(len(hits) == 1, f"Expected one crossing from {source} to {dest}, found {len(hits)}")
    row = hits[0]
    check = row.get("hold_check") or {}
    lanes = [(c.get("source_select"), c.get("dest_select")) for c in check.get("copy_lanes", [])
             if c.get("guarded") is False]
    expected = {(f"[{i}]", f"[{i + 11}]") for i in range(3)}
    require(len(lanes) == len(check.get("copy_lanes", [])) == 3 and set(lanes) == expected,
            f"Expected three direct USB status lanes, found {lanes}")
    return {"source": source, "dest": dest, "rule": row["rule"], "data_hold": check["status"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="new output directory")
    parser.add_argument("--report", type=Path, help="optional Earlgrey CDC HTML or JSON to compare")
    args = parser.parse_args()
    args.output.mkdir(parents=True)
    extract(args.output)
    prove(args.output)
    if args.report:
        print(json.dumps(compare(read_report(args.report)), indent=2))


if __name__ == "__main__":
    main()
