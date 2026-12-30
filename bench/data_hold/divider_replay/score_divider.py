# SPDX-License-Identifier: MIT
"""Compare a tool run to fixed divider labels without changing the labels."""

import argparse
import csv
import json
import re
import subprocess
from collections import Counter
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .circuits import CASES, emit, labels
else:
    from circuits import CASES, emit, labels


def grade(label, status):
    if label["pre"] != label["settled"]:
        return "order_sensitive"
    if status not in ("violated", "proven"):
        return status
    if label["settled"] == "changed":
        return "matched" if status == "violated" else "miss"
    return "false_alarm" if status == "violated" else "matched"


def sites(row, case):
    path = case / "top.sv"
    lines = path.read_text().splitlines()
    for side, token in (("source", "payload"), ("dest", "stage1")):
        loc = (row[side + "_line"], row[side + "_column"])
        declaration = next(
            (i, line.index(token) + 1) for i, line in enumerate(lines, 1) if f"logic [1:0] {token};" in line
        )
        if Path(row[side + "_file"]) != path or loc != declaration:
            raise ValueError(f"Wrong declaration for {token} in {case}")
        writes = {
            (i, m.start() + 1)
            for i, line in enumerate(lines, 1)
            for m in re.finditer(rf"\b{token}\s*<=", line)
        }
        actual = row[side + "_writes"]
        if (
            any(Path(w["file"]) != path for w in actual)
            or {(w["line"], w["column"]) for w in actual} != writes
        ):
            raise ValueError(f"Wrong write locations for {token} in {case}")


def driver(name, stop, required):
    if stop.get("kind") != "internal_clock":
        return "n/a"
    c = CASES[name]
    active = "rising" if c.event == "posedge" else "falling"
    expected = {
        "register": name + ".stage1",
        "clock": name + ".leaf",
        "event": c.event,
        "edge": "div " + active,
    }
    if any(stop.get(k) != v for k, v in expected.items()):
        raise ValueError(f"Wrong sampling edge for {name}")
    if not required and "driver_register" not in stop:
        return "missing"
    if (
        stop.get("driver_register"),
        stop.get("driver_clock"),
        stop.get("driver_event"),
        stop.get("folded_gates", 0),
    ) != (name + ".div", name + ".p", "posedge", int(bool(c.gate))):
        raise ValueError(f"Wrong divider source or gate count for {name}")
    return "verified"


def replayed(name, meta, capture):
    c = CASES[name]
    expected = {
        "side": "destination",
        "generated_clock": name + ".div",
        "generated_event": c.event,
        "parent_clock": name + ".p",
        "parent_event": "posedge",
        "reset": name + "." + c.div_reset,
        "reset_active": 0,
        "folded_gates": int(bool(c.gate)),
    }
    if name in ("direct_toggle", "one_shot_fall"):
        expected["state_bits"] = 1 if name == "direct_toggle" else 2
        expected["ticks"] = [{"step": capture, "parent_edges": 1}]
    ticks = meta.get("ticks")
    if not ticks or ticks[-1]["step"] != capture or any(meta.get(k) != v for k, v in expected.items()):
        raise ValueError(f"Wrong divider replay for {name}")
    return "replayed"


def run(binary, case, cut, required):
    name = case.name
    work = case / ("cut" if cut else "full")
    work.mkdir(exist_ok=True)
    args = [
        str(binary),
        "cdc",
        "--top",
        name,
        str(case / "top.sv"),
        "--sgdc",
        str(case / "mode.sgdc"),
        "--data-hold-direct",
        name + ".stage1",
        "--data-hold-vcd",
        "waves",
        "--format",
        "json",
        "-q",
        "-o",
        ".",
    ]
    if cut:
        args += ["-D", "CUT"]
    report = work / "cdc_report.json"
    report.unlink(missing_ok=True)
    for old in (work / "waves").glob("hold-*.vcd"):
        old.unlink()
    with (work / "svlens.log").open("w") as log:
        p = subprocess.run(args, cwd=work, stdout=log, stderr=subprocess.STDOUT, check=False, timeout=60)
    if p.returncode not in range(255) or not report.exists():
        raise ValueError(f"Missing report in {work}")
    rows = [
        x
        for x in json.loads(report.read_bytes())["crossings"]
        if x["source"] == name + ".payload" and x["dest"] == name + ".stage1" and x["rule"] == "Ac_cdc04"
    ]
    if not rows:
        return "missing_crossing", "", "n/a"
    (row,) = rows
    sites(row, case)
    hold = row.get("hold_check", {})
    stop = hold.get("clock_replay", {})
    status = hold.get("status", "not_checked")
    if status == "unproven" and (hold.get("trace") or hold.get("vcd")):
        raise ValueError(f"Unexpected evidence in {work}")
    if status == "violated" and (not hold.get("trace") or not (work / hold.get("vcd", "")).is_file()):
        raise ValueError(f"Missing replay evidence in {work}")
    if hold.get("divider_replay") and (status != "violated" or cut or stop):
        raise ValueError(f"Unexpected parent evidence in {work}")
    if not cut and status == "violated" and (required or "divider_replay" in hold):
        return status, "", replayed(name, hold.get("divider_replay", {}), hold["vcd_capture_step"])
    return status, stop.get("kind", ""), "n/a" if cut else driver(name, stop, required)


def score(binary, out, required=False):
    result = []
    out = out.resolve()
    (out / "results.csv").unlink(missing_ok=True)
    for name, label in labels().items():
        case = emit(out, name)
        status, stop, location = run(binary.resolve(), case, False, required)
        external, external_stop, _ = run(binary.resolve(), case, True, False)
        result.append(
            {
                "case": name,
                "group": label["group"],
                "status": status,
                "stop": stop,
                "driver": location,
                "grade": grade(label, status),
                "cut_status": external,
                "cut_stop": external_stop,
                "if_reused": grade(label, external),
            }
        )
    with (out / "results.csv").open("w") as f:
        writer = csv.DictWriter(f, fieldnames=list(result[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(result)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--svlens", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--require-driver", action="store_true")
    args = parser.parse_args()
    rows = score(args.svlens, args.output, args.require_driver)
    for key in ("grade", "if_reused", "driver"):
        print(key, dict(Counter(r[key] for r in rows)))
    if any(r["grade"] in ("false_alarm", "miss") or r["status"] == "missing_crossing" for r in rows):
        raise SystemExit("Unexpected original-clock verdict. Inspect results.csv.")
