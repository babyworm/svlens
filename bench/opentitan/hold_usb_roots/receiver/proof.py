# SPDX-License-Identifier: MIT
"""Check local data-hold flags at the first actual system sample after USB edge 15."""

import hashlib
import json
from bisect import bisect_left
from shutil import copyfile

from bench.opentitan.hold_flash.flash import yosys
from bench.opentitan.hold_usb_clocks.usb_clocks import START
from bench.opentitan.hold_usb_idle.usb_idle import require
from bench.opentitan.hold_usb_review import reconnect


def interval(usb, system):
    require(len(usb) >= 15 and set(usb).isdisjoint(system), "Missing or simultaneous edges")
    i = bisect_left(system, usb[14])
    require(0 < i < len(system), "Missing previous or next active system sample")
    return system[i - 1], system[i]


def schedule(edges):
    resets = (edges["rst_usb_n"], edges["rst_sys_n"])
    if not any(resets):
        return []
    require(all(len(r) == 1 and r[0] < START for r in resets), "Inactive reset required throughout")
    usb = [t for t in edges["clk_usb"][::2] if t > START]
    system = [t for t in edges["clk_sys"][::2] if t > START]
    _, capture = interval(usb, system)
    ticks = sorted(usb + system)
    require(set(ticks).isdisjoint(edges["vbus"]), "Ambiguous VBUS edge")
    return [(int(t in usb), int(t in system), bisect_left(edges["vbus"], t) % 2)
            for t in ticks if t <= capture]


def run(link, out, cases):
    out.mkdir()
    copyfile(link, out / "dut.json")
    copyfile(reconnect.HERE / "reconnect.sv", out / "reconnect.sv")
    data = (out / "dut.json").read_bytes()
    (out / "dut.sha256").write_text(hashlib.sha256(data).hexdigest() + "  dut.json\n")
    width = len(json.loads(data)["modules"]["dut"]["ports"]["free_bits"]["bits"])
    sat = "sat -set-init-def -set-def-inputs"
    commands = ["read_json dut.json", f"read_verilog -sv -D FREE_BITS={width} reconnect.sv",
                "prep -top reconnect -flatten", "setundef -anyseq", "opt -full", "check -assert",
                f"{sat} -seq 1 -prove relations 1 -verify"]
    show = "".join(f" -show {k}" for k in (*reconnect.INPUTS, *reconnect.STATE, "link_d",
                                          *reconnect.CHECKS, *reconnect.MONITORS))
    checks = []
    for row, edges in cases:
        ticks = schedule(edges)
        if not ticks:
            continue
        name = row["name"]
        n = len(ticks)
        values = tuple(int(row[k]) for k in reconnect.CHECKS)
        query = sat
        for i, tick in enumerate(ticks, 1):
            query += "".join(f" -set-at {i} {k} {v}" for k, v in zip(reconnect.INPUTS, tick, strict=True))
        flags = "".join(f" -prove {k} {v}" for k, v in zip(reconnect.CHECKS, values, strict=True))
        commands.append(f"{query} -seq {n} -prove-skip {n-1}{flags} -verify")
        # Also demand a concrete model and replay all FF updates through the capture.
        end = "".join(f" -set-at {n+1} {k} 0" for k in reconnect.INPUTS)
        commands.append(f"{query} -seq {n+1}{end}{show} -dump_json {name}.json -dump_vcd {name}.vcd")
        checks.append((name, ticks, values))
    require(checks, "No active capture schedules")
    yosys(out, "captures", "\n".join(commands) + "\n")
    log = (out / "captures.log").read_text()
    require(log.count("SAT proof finished - no model found: SUCCESS!") == len(checks) + 1 and
            log.count("SAT solving finished - model found:") == len(checks), "Missing proof or witness")
    for name, ticks, values in checks:
        reconnect.replay(out, name, ticks, values)
    unique = len({tuple(ticks) for _, ticks, _ in checks})
    print(f"PASS D-pin equations and {len(checks)} active profiles ({unique} unique schedules) with SAT replay")
