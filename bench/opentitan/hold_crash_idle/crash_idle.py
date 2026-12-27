"""Extract the reset manager and wake recorder guards from flattened Earlgrey."""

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

from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

R = "u_rstmgr_aon."
P = "u_pwrmgr_aon."
W = P + "i_wake_info."
F = P + "i_fsm."


def source_lanes(top, drivers, root, dump):
    """Trace the complete FF bank through transparent buffers, preserving RTL indices."""
    nets = top["netnames"]
    clk = root(nets["u_rv_core_ibex.u_core.u_ibex_core.clk_i"]["bits"][0])
    if len(dump) != 128 or clk == root(nets[R + "clk_i"]["bits"][0]):
        raise ValueError("Unexpected CPU dump width or clock")
    rows = []
    dest = TOP + "." + R + "u_cpu_info.slots_q"
    seen = set()
    for slot, pin in enumerate(dump):
        bit = root(pin)
        if bit == "0":
            rows.append({"source": "", "first": 0, "dest": dest, "slot": slot, "width": 1})
            continue
        if not drivers.get(bit) or bit in seen:
            raise ValueError(f"Missing or aliased CPU dump bit {slot}")
        seen.add(bit)
        name, cell, lane = drivers[bit]
        path = name.removeprefix("$driver$")
        net = nets[path]
        ports = cell["connections"]
        if not (
            cell["type"] in {"$aldff", "$dff"}
            and int(cell["parameters"]["CLK_POLARITY"], 2)
            and root(ports["CLK"][0]) == clk
            and ports["Q"][lane] == net["bits"][lane] == bit
            and not net.get("upto")
        ):
            raise ValueError(f"Unexpected source of CPU dump bit {slot}")
        source = TOP + "." + path
        first = lane + net.get("offset", 0)
        if rows and source == rows[-1]["source"] and first == rows[-1]["first"] + rows[-1]["width"]:
            rows[-1]["width"] += 1
        else:
            rows.append({"source": source, "first": first, "dest": dest, "slot": slot, "width": 1})
    return rows


def pc_data(drivers, q, clk, root):
    """A DFF without reset has no initial PC promise, even when the receiver resets."""
    data = []
    for bit in q:
        _, cell, lane = drivers[bit]
        ports = cell["connections"]
        if not (cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2)
                and root(ports["CLK"][0]) == clk and ports["Q"][lane] == bit):
            raise ValueError("Expected positive-edge I-cache address FF without reset")
        data.append(ports["D"][lane])
    return data


def extract_pc(drivers, root, bits, dump):
    scope = "u_rv_core_ibex.u_core.u_ibex_core.if_stage_i.gen_icache.icache_i."
    q = bits(scope + "output_addr_q")
    if (len(q) != 31 or [root(x) for x in dump[64:96]] != ["0", *q]
            or root(bits(scope + "branch_mispredict_i")[0]) != "0"):
        raise ValueError("Unexpected I-cache dump mapping or branch configuration")
    pins = {name: bits(scope + name) for name in (
        "branch_i", "addr_i", "ready_i", "data_valid", "skid_valid_q", "skid_data_q", "skid_err_q",
        "output_data", "output_err",
    )}
    pins["q"] = q
    outputs = {
        "d": pc_data(drivers, q, root(bits(scope + "clk_i")[0]), root),
        "enabled": bits(scope + "output_addr_en"), "valid_o": bits(scope + "valid_o"),
        "addr_o": bits(scope + "addr_o"), "short_step": bits(scope + "addr_incr_two"),
    }
    cut = [bit for group in pins.values() for bit in group]
    if len(set(cut)) != len(cut) or not all(isinstance(bit, int) for bit in cut):
        raise ValueError("Missing or aliased I-cache control")
    cells, other = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    if other:
        raise ValueError("Unexpected registers in I-cache address cone")
    return module(cells, pins, outputs)


def compare(labels, crossings):
    scores = {(r["source"], r["dest"]): {"source": r["source"], "dest": r["dest"], "matches": 0, "checks": 0}
              for r in labels if r["source"]}
    for row in crossings:
        if key := scores.get((row["source"], row["dest"])):
            key["matches"] += 1
            key["checks"] += int(bool(row.get("hold_check")))
    return list(scores.values())


def write_rows(path, rows):
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def extract(top):
    drivers = index(top)

    def bits(path):
        return top["netnames"][path]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Cyclic buffer path")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    pins = {
        "dump_event": bits(R + "dump_capture"),
        "dump": bits(R + "u_cpu_info.dump_i"),
        "unlocked": bits(R + "u_reg.cpu_regwen_qs"),
        "cfg": bits(P + "u_reg.ctrl_cfg_regwen_qs"),
        "sleeping": bits(P + "pwr_cpu_i"),
        "fsm": bits(F + "state_q"),
    }
    for prefix, scope in (("rst", R), ("pwr", P)):
        for name in ("reg_we", "reg_addr", "reg_error", "reg_wdata"):
            pins[prefix + "_" + name] = bits(scope + "u_reg." + name)
    for name in ("abort_i", "wr_i", "data_i", "wakeups_i", "record_dis_i"):
        pins[name] = bits(W + name)
    outputs = {
        "capture": bits(R + "u_cpu_info.dump_capture_i"),
        "cpu_we": bits(R + "u_reg.cpu_info_ctrl_en_we"),
        "hint_we": bits(P + "u_reg.control_low_power_hint_we"),
        "start": bits(W + "start_capture"),
        "fall": bits(W + "fall_through_i"),
        "entry": bits(F + "low_power_entry_i"),
        "sw_hint": bits(P + "low_power_hint"),
    }
    rows = []
    for label, path, width, initial in (
        ("en", R + "u_reg.u_cpu_info_ctrl_en.q", 1, "0"),
        ("slots", R + "u_cpu_info.slots_q", 128, "0"),
        ("hint", P + "u_reg.u_control_low_power_hint.q", 1, "0"),
        ("record", W + "record_en", 1, "0"),
        ("info", W + "info", 7, "0"),
        ("previous", W + "start_capture_q1", 1, "1"),
        ("low_power", F + "low_power_q", 1, "1"),
    ):
        scope = R if path.startswith(R) else P
        q = bits(path)
        reset = R + "local_rst_n" if label == "en" else scope + "rst_ni"
        if len(q) != width:
            raise ValueError(f"Unexpected width for {path}")
        # Slang emits the four slots as separate 32-bit FFs.
        data = []
        for bit in q:
            _, cell, lane = drivers[bit]
            ports = cell["connections"]
            if not (
                cell["type"] == "$aldff"
                and ports["Q"][lane] == bit
                and ports["AD"][lane] == initial
                and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
                and int(cell["parameters"]["CLK_POLARITY"], 2)
                and root(ports["ALOAD"][0]) == root(bits(reset)[0])
                and root(ports["CLK"][0]) == root(bits(scope + "clk_i")[0])
            ):
                raise ValueError(f"Unexpected reset or clock for {path}")
            data.append(ports["D"][lane])
        rows.append((TOP + "." + path, width, reset, initial * width))
        pins[label] = q
        # Observation history allows any power transition compatible with
        # the event guard. Do not assume that low power resets low.
        if label != "low_power":
            outputs[label + "_d"] = data
    for name in ("pwrmgr_aon_low_power", W + "start_capture_i"):
        if root(bits(name)[0]) != pins["low_power"][0]:
            raise ValueError(f"Unexpected power alias {name}")
    cut = [bit for group in pins.values() for bit in group]
    if len(set(cut)) != len(cut) or not all(isinstance(bit, int) for bit in cut):
        raise ValueError("Missing or aliased input in receiver cuts")
    cells, other = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    if other:
        raise ValueError(f"Unexpected registers in receiver cuts: {sorted(other)[:10]}")
    lanes = source_lanes(top, drivers, root, pins["dump"])
    return module(cells, pins, outputs), rows, lanes, extract_pc(drivers, root, bits, pins["dump"])


def witnesses(filename, fixed, inputs):
    # Only constrain the stimulus columns. The tests compare the other columns with SAT.
    with (HERE / filename).open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["case"]
            stimulus = " ".join(f"-set {key} {int(row[key])}" for key in inputs)
            yield name, (f"sat -set-def-inputs {fixed} {stimulus} "
                         f"-show-inputs -show-outputs -dump_json {name}.json\n")


def check_schedule(row, signals):
    """Replay the receiver and compare each sample, including repeated values."""
    active = int(row["unlocked"])
    step = int(row["cpu_step"])
    value = int("0000000c" * 4, 16)
    mask = int(row["take_new"], 16)
    expected = {
        "arm": [1, 0, 0, 0], "unlocked": [active] * 4,
        "next_dump": [value] * 4, "take_new": [mask] * 4,
        "sys_tick": [1, 0, 1, 0], "dump_event": [0, 0, 1, 0],
        "cpu_tick": [int(k == step) for k in range(1, 5)],
        "en": [0, active, active, 0], "capture": [0, 0, active, 0],
        "source_q": [0] * step + [value] * (4 - step),
        "sampled": [0] * (step - 1) + [value & mask] + [value] * (4 - step),
        "slots": [0, 0, 0, int(row["stored"], 16)],
    }
    check_wave(row["case"], signals, expected)


def check_wave(case, signals, expected):
    for signal in signals:
        name = signal["name"]
        if name not in expected:
            continue
        values = []
        # The leading unsampled vector marker may have its own empty data field.
        data = iter(v for v in signal.get("data", ()) if v)
        for i, token in enumerate(signal["wave"]):
            if token == "=":
                values.append(int(next(data), 2))
            elif token == "." and i:
                values.append(values[-1])
            elif token == "4" and not i:
                values.append(None)
            else:
                values.append(int(token, 2))
        if values[1:] != expected.pop(name):
            raise ValueError(f"Unexpected {name} trace for {case}")
    if expected:
        raise ValueError(f"Missing trace signals {sorted(expected)}")


def validate_timing(cases):
    """Pin each named experiment independently of the CSV used to drive SAT."""
    # CPU edge, write permission, new-data mask and captured value per 32-bit word.
    expected = {
        "prior": (2, 1, 0, 12),
        "coincident_old": (3, 1, 0, 0),
        "coincident_new": (3, 1, 0xffffffff, 12),
        "coincident_mix": (3, 1, 4, 4),
        "locked": (3, 0, 0xffffffff, 0),
    }
    if len(cases) != len(expected) or {row["case"] for row in cases} != set(expected):
        raise ValueError("Expected exactly one row per CPU timing case")
    for row in cases:
        step, unlocked, mask, stored = expected[row["case"]]
        if (row["cpu_step"], row["unlocked"], row["take_new"], row["stored"]) != (
            str(step), str(unlocked), f"{mask:08x}" * 4, f"{stored:08x}" * 4
        ):
            raise ValueError(f"Invalid CPU timing schedule or label for {row['case']}")


def timing(out):
    with (HERE / "timing.csv").open(newline="") as stream:
        cases = list(csv.DictReader(stream))
    validate_timing(cases)
    (out / "timing.sv").write_bytes((HERE / "timing.sv").read_bytes())
    sat = "sat -seq 4 -set-init-zero -set-def-inputs"
    schedule = (sat + " -set sys_tick 0 -set-at 1 sys_tick 1 -set-at 3 sys_tick 1"
                " -set arm 0 -set-at 1 arm 1 -set dump_event 0 -set-at 3 dump_event 1 -set cpu_tick 0")
    commands = [
        "read_json bank.json", "read_verilog -sv timing.sv", "prep -top timing -flatten", "opt -full",
        "check -assert",
        sat + " -set unlocked 0 -prove slots 0 -prove en 0 -verify",
        schedule + " -set unlocked 1 -set-at 2 cpu_tick 1 -prove-skip 3 -prove consistent 1 -prove en 0 -verify",
    ]
    for row in cases:
        name = row["case"]
        for suffix in ("vcd", "json"):
            (out / f"{name}.{suffix}").unlink(missing_ok=True)
        commands.append(
            schedule + f" -set unlocked {row['unlocked']} -set-at {row['cpu_step']} cpu_tick 1"
            f" -set take_new 128'h{row['take_new']} -set next_dump 128'h{'0000000c' * 4}"
            f" -show-inputs -show-outputs -dump_json {name}.json -dump_vcd {name}.vcd"
        )
    yosys(out, "timing", "\n".join(commands) + "\n")
    log = (out / "timing.log").read_text()
    if log.count("no model found: SUCCESS!") != 2 or log.count("SAT solving finished - model found:") != len(cases):
        raise ValueError("Missing timing proof or witness")
    for row in cases:
        check_schedule(row, json.loads((out / f"{row['case']}.json").read_bytes())["signal"])


def next_pc(out, pc):
    (out / "pc.json").write_text(json.dumps({"modules": {"pc_ff": pc}}))
    (out / "nextpc.sv").write_bytes((HERE / "nextpc.sv").read_bytes())
    controls = dict(witnesses("nextpc.csv", "-set skid_valid_q 0", (
        "addr", "ready_i", "data_valid", "branch_i", "addr_i", "output_data", "output_err",
    )))
    for name in controls:
        (out / f"{name}.json").unlink(missing_ok=True)
    commands = [
        "read_json pc.json", "read_verilog -sv nextpc.sv", "prep -top nextpc -flatten", "opt -full",
        "check -assert",
        "sat -set-def-inputs -prove update_error 0 -verify",
        "sat -set-def-inputs -set branch_i 0 -set ready_i 0 -prove changed 0 -verify",
        "sat -set-def-inputs -set branch_i 0 -set ready_i 1 -set valid_o 1 -prove changed 1 -verify",
    ]
    yosys(out, "nextpc", "\n".join(commands) + "\n" + "".join(controls.values()))
    if not all((out / f"{name}.json").is_file() for name in controls):
        raise ValueError("Missing I-cache address witness")


def check_pc_schedule(row, signals):
    step = int(row["cpu_step"])
    event = int(row["event_step"])
    ready = int(row["ready"])
    mask = int(row["take_new"], 16)
    pc = int(row["pc"])
    before = pc if step == 2 else 252
    check_wave(row["case"], signals, {
        "arm": [1, 0, 0, 0], "redirect": [1, 0, 0, 0], "ready": [ready] * 4,
        "sys_tick": [1, 0, 1, 0], "dump_event": [int(k == event) for k in range(1, 5)],
        "cpu_tick": [1, int(step == 2), int(step == 3), 0],
        "fetched": [0, ready * int(step == 2), ready * int(step == 3), 0],
        "en": [0, 1, 1, int(event == 1)], "capture": [0, 0, int(event == 3), 0],
        "take_new": [0, 0, mask, 0], "pc": [0, 252, before, pc],
        "sampled": [0, 252, (before & ~mask) | (pc & mask), pc],
        "stored": [0, 0, 0, int(row["stored"])],
    })


def validate_pc_cases(cases):
    # SAT checks the outcomes. Independently reject swapped or missing schedules.
    expected = {
        "pc_prior": (2, 3, 1, 0), "pc_old": (3, 3, 1, 0), "pc_new": (3, 3, 1, 0xffffffff),
        "pc_mix": (3, 3, 1, 256), "pc_stall": (3, 3, 0, 0xffffffff), "pc_early": (3, 1, 1, 0),
    }
    if len(cases) != len(expected) or {row["case"] for row in cases} != set(expected):
        raise ValueError("Expected exactly one row per PC capture case")
    for row in cases:
        step, event, ready, mask = expected[row["case"]]
        if (row["cpu_step"], row["event_step"], row["ready"], row["take_new"]) != (
            str(step), str(event), str(ready), f"{mask:08x}"
        ):
            raise ValueError(f"Invalid PC capture schedule for {row['case']}")


def pc_capture(out):
    (out / "pc_capture.sv").write_bytes((HERE / "pc_capture.sv").read_bytes())
    with (HERE / "pc_capture.csv").open(newline="") as stream:
        cases = list(csv.DictReader(stream))
    validate_pc_cases(cases)
    commands = [
        "read_json pc.json", "read_json bank.json", "read_verilog -sv timing.sv pc_capture.sv",
        "prep -top pc_capture -flatten", "opt -full", "check -assert",
    ]
    for row in cases:
        name = row["case"]
        for field in ("stored", "pc"):
            if not 0 <= int(row[field]) < (1 << 32):
                raise ValueError(f"Invalid {field} for {name}")
        for suffix in ("vcd", "json"):
            (out / f"{name}.{suffix}").unlink(missing_ok=True)
        # Only the receiver starts at reset. Redirect must establish the PC for any start.
        schedule = (
            "sat -seq 4 -set-init-def -set-def-inputs -set-at 1 en 0 -set-at 1 stored 0"
            " -set arm 0 -set-at 1 arm 1 -set redirect 0 -set-at 1 redirect 1"
            " -set sys_tick 0 -set-at 1 sys_tick 1 -set-at 3 sys_tick 1"
            f" -set cpu_tick 0 -set-at 1 cpu_tick 1 -set-at {row['cpu_step']} cpu_tick 1"
            f" -set dump_event 0 -set-at {row['event_step']} dump_event 1 -set ready {row['ready']}"
            f" -set take_new 0 -set-at 3 take_new 32'h{row['take_new']}"
        )
        commands.append(schedule + f" -prove-skip 3 -prove pc {row['pc']} -prove stored {row['stored']} -verify")
        commands.append(schedule + " -set-at 1 pc 0 -show-inputs -show-outputs"
                        f" -dump_json {name}.json -dump_vcd {name}.vcd")
    yosys(out, "pc_capture", "\n".join(commands) + "\n")
    log = (out / "pc_capture.log").read_text()
    if log.count("no model found: SUCCESS!") != 6 or log.count("SAT solving finished - model found:") != 6:
        raise ValueError("Missing I-cache capture proof or witness")
    for row in cases:
        check_pc_schedule(row, json.loads((out / f"{row['case']}.json").read_bytes())["signal"])


def run(out, net=None, report=None):
    out.mkdir(parents=True, exist_ok=True)
    traffic = dict(witnesses("cpu.csv", "-set rst_reg_we 1 -set dump_event 1 -set en 0",
                             ("rst_reg_addr", "rst_reg_wdata", "unlocked", "rst_reg_error")))
    traffic.update(witnesses("wake.csv", "-set pwr_reg_we 1 -set hint 0 -set record 0 -set info 0",
                             ("pwr_reg_addr", "pwr_reg_wdata", "cfg", "pwr_reg_error",
                              "previous", "low_power", "record_dis_i")))
    controls = ("enable", "capture", "hint_write", "cpu0", "cpu1", "reentry", *traffic)
    for name in ("banks.csv", "lanes.csv", "coverage.csv", *(f"{label}.json" for label in controls)):
        (out / name).unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        path = HERE.parent / name
        if str(path) not in files or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Missing or changed pinned RTL: {name}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(
                work,
                "elab",
                f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                "flatten\nwrite_json -noscopeinfo net.json\n",
            )
            net = work / "net.json"
        dut, rows, lanes, pc = extract(json.loads(net.read_bytes())["modules"][TOP])
    (out / "bank.json").write_text(json.dumps({"modules": {"bank": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    yosys(out, "prove", (HERE / "prove.ys").read_text() + "\n" + "".join(traffic.values()))
    if not all((out / f"{name}.json").is_file() for name in controls):
        raise ValueError("Missing witness")
    timing(out)
    next_pc(out, pc)
    pc_capture(out)
    write_rows(out / "lanes.csv", lanes)
    if report is not None:
        write_rows(out / "coverage.csv", compare(lanes, json.loads(report.read_bytes())["crossings"]))
    with (out / "banks.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("bank", "width", "reset", "initial"))
        writer.writerows(rows)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted, flattened Slang JSON for the pinned top")
    cli.add_argument("--report", type=Path, help="Optional CDC JSON for FF bank coverage")
    args = cli.parse_args()
    run(args.output, args.net, args.report)
