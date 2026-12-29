"""Prove the shared CPU dump capture guard and replay its boundary cases."""

import argparse
import csv
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_cpu_reset.extract import prepare
from bench.opentitan.hold_usb_link.usb_link import timeline

SHOW = [
    "ps", "cause", "ip", "clk_main_en", "ticks", "recent_ticks", "sys_src", "cpu_up", "armed", "capture",
    "dump_capture", "first_reset", "low_power", "reg_we", "clk_status", "reset_reqs", "ndm",
    "ndmreset_req_q", "active", "eligible", "before_pc", "incoming", "stored", "ready_i", "bad",
]
FRONT = """
prep -top cpu -flatten
async2sync
opt -full
check -assert
"""
AIG = """techmap
opt -full
dffunmap
aigmap
opt_clean
write_aiger -zinit cpu.aig
"""
# These schedules drive the cut inputs. No capture or stored result is constrained.
BASE = (
    "-set-init-def -set-def-inputs -set release_power 1 -set release_clock 1 -set release_local 1 "
    "-set other_open 1 -set reg_addr 24 -set reg_wdata 1 -set reg_we 0 -set reg_error 0 "
    "-set ndm 0 -set ticks 3 -set low_entry 0 -set ready_i 0 -set-at 1 before_pc 252 "
    "-set req_up 0 -set-at 2 req_up 1 -set otp_done 1 -set lc_done 1 -set rom_done 1 "
    "-set rom_good 1 -set ack_down 1 -set main_pd_n 1 -set otp_idle 1 -set lc_idle 1 "
    "-set flash_idle 1 -set reset_reqs 0"
)
FALL_THROUGH = "-set-at 30 reset_reqs 1 -set-at 42 reset_reqs 1 -set-at 43 reset_reqs 1"
CASES = {
    "quiet": "-set-at 32 ready_i 1",
    "ndm": "-set-at 33 ndm 1 -set-at 35 ready_i 1",
    "reopen": "-set-at 31 reset_reqs 1 -set-at 40 reset_reqs 1 -set-at 41 reset_reqs 1",
    "power": "-set-at 31 low_entry 1 -set-at 41 low_entry 1 -set-at 42 low_entry 1 -set-at 48 req_up 1",
}
for case in ("late", "stall", "locked", "two", "split"):
    CASES[case] = (
        f"{FALL_THROUGH} -set-at 44 ticks 0 -set-at 45 ticks {int(case == 'split')} "
        f"-set-at 46 ticks {2 if case == 'two' else 1} -set-at 46 ready_i {int(case != 'stall')}"
    )


def command(out, name, args):
    log = out / f"{name}.log"
    with log.open("w") as stream:
        subprocess.run(args, cwd=out, stdout=stream, stderr=subprocess.STDOUT, timeout=90, check=True)
    return log.read_text()


def verify_trace(path, label):
    data = {
        s["name"]: timeline(s) for s in json.loads(path.read_text())["signal"] if s["name"] in SHOW
    }
    steps = label["step"] + 1
    if set(data) != set(SHOW) or any(len(col) != steps for col in data.values()):
        raise ValueError(f"Incomplete trace {path}")
    rows = [dict(zip(SHOW, values, strict=True)) for values in zip(*(data[key] for key in SHOW), strict=True)]
    if not rows[29]["active"] or not rows[0]["first_reset"] or rows[0]["armed"] or rows[0]["stored"]:
        raise ValueError(f"Missing controller reset or active control in {path}")
    gate = cpu = (0, 0)
    for i, s in enumerate(rows):
        if not s["sys_src"]:
            cpu = (0, 0)
        eligible = bool(s["ticks"] and gate[1] and cpu[1])
        for _ in range(s["ticks"]):
            gate = (s["ip"], gate[0])
            cpu = (s["sys_src"], cpu[0])
        event = s["cause"] in (1, 2) or (not s["cause"] and s["ndmreset_req_q"])
        expected = {
            "clk_main_en": gate[1], "cpu_up": cpu[1], "eligible": eligible,
            "recent_ticks": sum(data["ticks"][max(0, i-2):i+1]),
            "reg_we": i+1 == label["arm"], "dump_capture": event and not s["first_reset"],
            "capture": s["armed"] and s["dump_capture"], "bad": 0,
            "incoming": s["before_pc"] + 4 * (eligible and s["ready_i"]),
        }
        if i:
            prev = rows[i-1]
            expected["before_pc"] = prev["incoming"]
            expected["stored"] = prev["incoming"] if prev["capture"] else prev["stored"]
        if i+1 < label["step"] and s["capture"]:
            raise ValueError(f"Premature capture at {i+1} in {path}")
        for key, value in expected.items():
            if s[key] != value:
                raise ValueError(f"{path} step {i+1} expected {key}={value}, got {s[key]}")
    target = dict(rows[-2], stored_after=rows[-1]["stored"])
    # The one-edge witness must also defeat a four-interval bound.
    short = label["clk_main_en"] and label["recent_ticks"] == 1 and label["capture"]
    if short and sum(data["ticks"][-5:-1]) < 2:
        raise ValueError(f"Missing four-interval control in {path}")
    for key, value in label.items():
        if key not in ("arm", "step") and target[key] != value:
            raise ValueError(f"{path} expected {key}={value}, got {target[key]}")
    with path.with_suffix(".csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=["step", *SHOW])
        writer.writeheader()
        writer.writerows(dict(s, step=i) for i, s in enumerate(rows, 1))


def run(out):
    out.mkdir(parents=True, exist_ok=True)
    front = prepare(out) + "\n" + FRONT
    (out / "verify.ys").write_text(front + AIG)
    (out / "cpu.aig").unlink(missing_ok=True)
    yosys = ["yosys", "-m", "slang", "-Q", "-s"]
    command(out, "verify", [*yosys, "verify.ys"])
    result = command(out, "pdr", ["yosys-abc", "-c", "read_aiger cpu.aig; pdr"])
    if "Property proved." not in result:
        raise ValueError(f"CPU dump proof failed. See {out / 'pdr.log'}")
    print("PDR proved conditional capture exclusion and reset-cause invariants.", flush=True)

    rows = list(csv.DictReader((HERE / "expected.csv").read_text().splitlines()))
    if sorted(r["name"] for r in rows) != sorted(CASES):
        raise ValueError("Missing or duplicate case labels")
    for row in rows:
        name = row.pop("name")
        label = {k: int(v) for k, v in row.items()}
        for suffix in ("json", "vcd", "csv"):
            (out / f"{name}.{suffix}").unlink(missing_ok=True)
        query = (
            f"sat -seq {label['step'] + 1} {BASE} -set-at {label['arm']} reg_we 1 "
            f"-set cpu_regwen_qs {int(name != 'locked')} {CASES[name]} -show {','.join(SHOW)} "
            f"-dump_json {name}.json -dump_vcd {name}.vcd\n"
        )
        (out / f"{name}.ys").write_text(front + query)
        log = command(out, name, [*yosys, f"{name}.ys"])
        if "SAT solving finished - model found:" not in log or not (out / f"{name}.vcd").stat().st_size:
            raise ValueError(f"Missing witness for {name}")
        verify_trace(out / f"{name}.json", label)
        print(f"{name} step {label['step']} capture={label['capture']} slot2={label['stored_after']}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    run(parser.parse_args().output.resolve())
