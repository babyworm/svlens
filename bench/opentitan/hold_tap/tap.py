"""Prove separation of one reset FF from the D and clock cones of both TAPs on pinned Earlgrey."""

import argparse
import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
SOURCE = "u_rstmgr_aon.u_aon_sys_io_div4.u_sync_2.q_o"
STRAP = "u_pinmux_aon.u_pinmux_strap_sampling.tap_strap_q"
TAPS = ("u_dm_top.dap.i_dmi_jtag_tap", "u_lc_ctrl.u_dmi_jtag.i_dmi_jtag_tap")
DMI_WIDTHS = {"dr_q": 41, "state_q": 3, "address_q": 7, "data_q": 32, "error_q": 2}
TAP_WIDTHS = {
    "jtag_ir_shift_q": 5, "jtag_ir_q": 5, "td_o": 1, "tdo_oe_o": 1,
    "tap_state_q": 4, "idcode_q": 32, "bypass_q": 1, "dtmcs_q": 32,
}


def destinations(tap, full):
    if not full:
        return [tap + ".tap_state_q"]
    dmi = tap.rsplit(".", 1)[0]
    return [dmi + "." + q for q in DMI_WIDTHS] + [tap + "." + q for q in TAP_WIDTHS]


def fixed_memories(cells):
    """Only synchronous writes can be cut at the common pre-edge storage."""
    ports = {}
    for cell in cells:
        params = cell["parameters"]
        if "MEMID" in params:
            ports.setdefault(params["MEMID"], []).append((cell["type"], int(params.get("CLK_ENABLE", "0"), 2)))
    return frozenset(name for name, kinds in ports.items() if sorted(kinds) == [("$memrd_v2", 0), ("$memwr_v2", 1)])


def support(drivers, inputs, bits, memories=frozenset()):
    """Conservative bit support at fixed FF outputs. Follow even transparent latches."""
    todo = list(bits)
    seen = set()
    while todo:
        bit = todo.pop()
        if bit in seen or isinstance(bit, str):
            continue
        seen.add(bit)
        if bit in inputs:
            continue
        driver = drivers.get(bit)
        if not driver:
            raise ValueError(f"Unknown or ambiguous driver at bit {bit}")
        cell, lane = driver
        kind = cell["type"]
        ports = cell["connections"]
        if kind == "$aldff":
            continue
        if kind == "$buf":
            # Slang packs unrelated JTAG ports into one bus.
            todo.append(ports["A"][lane])
        elif kind == "$mux":
            todo.extend((ports["A"][lane], ports["B"][lane], *ports["S"]))
        elif kind == "$memrd_v2" and cell["parameters"]["MEMID"] in memories:
            # The response FIFO data still depends on its read address.
            for port in ("ADDR", "EN", "ARST", "SRST"):
                todo.extend(ports[port])
        elif kind in {
            "$pmux", "$and", "$or", "$logic_not", "$eq", "$dlatch", "$logic_and", "$logic_or",
            "$not", "$sub", "$xor", "$reduce_or", "$reduce_bool",
        }:
            for port, values in ports.items():
                if port not in {"Y", "Q"}:
                    todo.extend(values)
        else:
            raise ValueError(f"Unsupported cell {kind} driving bit {bit}")
    return seen


def data_inputs(drivers, q, clock, reset, reset_value):
    """Slang splits dtmcs_q into eight FFs. Reassemble D in the RTL lane order."""
    if not q or len(set(q)) != len(q):
        raise ValueError("Missing or duplicate FF lanes")
    data = []
    for position, bit in enumerate(q):
        driver = drivers.get(bit)
        if not driver or driver[0]["type"] != "$aldff":
            raise ValueError(f"Expected one asynchronously loaded FF at bit {bit}")
        cell, lane = driver
        params, pins = cell["parameters"], cell["connections"]
        if (
            int(params["CLK_POLARITY"], 2) != 1 or int(params["ALOAD_POLARITY"], 2) != 0
            or pins["CLK"] != clock or pins["ALOAD"] != reset
            or pins["AD"][lane] != str((reset_value >> position) & 1)
        ):
            raise ValueError(f"Unexpected capture or reset semantics at bit {bit}")
        data.append(pins["D"][lane])
    return data


def reset_only(drivers, inputs, pins, source, memories=frozenset()):
    cones = {pin: support(drivers, inputs, pins[pin], memories) for pin in ("D", "CLK", "ALOAD")}
    reached = {pin for pin, cone in cones.items() if source in cone}
    if reached != {"ALOAD"}:
        raise ValueError(f"Unexpected source support at receiver pins: {reached}")
    return cones


def check(module, full=False):
    drivers = {}
    for cell in module["cells"].values():
        for port, direction in cell["port_directions"].items():
            if direction == "output":
                for lane, bit in enumerate(cell["connections"][port]):
                    if isinstance(bit, int):
                        drivers[bit] = (cell, lane) if bit not in drivers else None
    inputs = {b for p in module["ports"].values() if p["direction"] == "input" for b in p["bits"]}
    nets = {k: v["bits"] for k, v in module["netnames"].items()}

    def flop(name):
        q = nets[name]
        cell, _ = drivers[q[0]]
        if cell["type"] != "$aldff" or cell["connections"]["Q"] != q:
            raise ValueError(f"Unexpected FF for {name}")
        return cell

    (source,) = flop(SOURCE)["connections"]["Q"]
    straps = flop(STRAP)["connections"]
    if source not in support(drivers, inputs, straps["ALOAD"]):
        raise ValueError("Missing reset path to TAP selection straps")

    memories = fixed_memories(module["cells"].values()) if full else frozenset()
    for tap in TAPS:
        parent = tap.split(".")[0]
        values = {"tap_state_q": 1, "jtag_ir_q": 1, "idcode_q": 0x04F5484D if parent == "u_dm_top" else 1}
        for dest in destinations(tap, full):
            scope, name = dest.rsplit(".", 1)
            clock = nets[scope + (".tck_n" if name in {"td_o", "tdo_oe_o"} else ".tck_i")]
            reset = nets[scope + ".trst_ni"]
            q = nets[dest]
            if len(q) != (TAP_WIDTHS if scope == tap else DMI_WIDTHS)[name]:
                raise ValueError(f"Unexpected width at {dest}")
            data = data_inputs(drivers, q, clock, reset, values.get(name, 0))
            if name.endswith("_q") and data != nets[dest[:-1] + "d"]:
                raise ValueError(f"Unexpected data input at {dest}")
            pins = {"D": data, "CLK": clock, "ALOAD": reset}
            cones = reset_only(drivers, inputs, pins, source, memories)
            if (
                not set(nets[parent + ".tck_muxed"]) <= cones["CLK"]
                or not set(nets[parent + ".trst_n_muxed"]) <= cones["ALOAD"]
            ):
                raise ValueError(f"Missing receiver mux at {dest}")
            if name == "tap_state_q" and not set(q + nets[tap + ".tms_i"] + straps["Q"]) <= cones["D"]:
                raise ValueError(f"Missing prestate, TMS or strap path to {dest}")
            yield {
                "source": "top_earlgrey." + SOURCE,
                "dest": "top_earlgrey." + dest,
                "clock": "top_earlgrey." + parent + ".tck_muxed",
                "async_reset_n": "top_earlgrey." + parent + ".trst_n_muxed",
                "source_in_cone_at_fixed_ff_outputs": {pin: source in cone for pin, cone in cones.items()},
                "source_in_strap_reset_cone": True,
            }


def compare(reference, rows):
    matches = {(r["source"], r["dest"]): [] for r in reference}
    for row in rows:
        pair = row["source"], row["dest"]
        if pair in matches and row.get("hold_check"):
            matches[pair].append(row)
    for pair, found in matches.items():
        if len(found) != 1:
            raise ValueError(f"{pair} has {len(found)} hold checks")
        row, = found
        check = row["hold_check"]
        if (row["category"] != "VIOLATION" or check.get("status") != "unproven"
                or check.get("async_control_cut") is not True):
            raise ValueError(f"Missing control-path diagnostic or changed warning for {pair}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--filelist", type=Path, default=ROOT.parent / "filelists/top_earlgrey.f")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--full", action="store_true", help="check all 26 DMI and TAP registers")
    parser.add_argument("--report", type=Path, help="check an Earlgrey declarations-only CDC report")
    args = parser.parse_args()
    files = args.filelist.read_text().splitlines()
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unreviewed input {path}")
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "earlgrey.f").symlink_to(args.filelist.resolve())
        commands = (
            "read_slang --top top_earlgrey --single-unit --ignore-assertions -F earlgrey.f; "
            "flatten; write_json -noscopeinfo net.json"
        )
        subprocess.run([args.yosys, "-m", "slang", "-Q", "-T", "-q", "-p", commands], check=True, cwd=work)
        rows = list(check(json.loads((work / "net.json").read_bytes())["modules"]["top_earlgrey"], full=args.full))
    if args.report:
        compare(rows, json.loads(args.report.read_bytes())["crossings"])
    print(json.dumps(rows, indent=2))


if __name__ == "__main__":
    main()
