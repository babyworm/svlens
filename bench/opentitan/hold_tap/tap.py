"""Prove separation of one reset FF from both TAP D cones on pinned Earlgrey."""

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


def support(drivers, inputs, bits):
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
        elif kind in {"$pmux", "$and", "$or", "$logic_not", "$eq", "$dlatch"}:
            for port, values in ports.items():
                if port not in {"Y", "Q"}:
                    todo.extend(values)
        else:
            raise ValueError(f"Unsupported cell {kind} driving bit {bit}")
    return seen


def check(module):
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

    for tap in TAPS:
        dest = tap + ".tap_state_q"
        ff = flop(dest)
        p = ff["parameters"]
        c = ff["connections"]
        if (
            int(p["CLK_POLARITY"], 2) != 1
            or int(p["ALOAD_POLARITY"], 2) != 0
            or c
            != {
                "Q": nets[dest],
                "D": nets[tap + ".tap_state_d"],
                "CLK": nets[tap + ".tck_i"],
                "ALOAD": nets[tap + ".trst_ni"],
                "AD": ["1", "0", "0", "0"],
            }
        ):
            raise ValueError(f"Unexpected capture or reset semantics at {dest}")
        cones = {pin: support(drivers, inputs, c[pin]) for pin in ("D", "CLK", "ALOAD")}
        parent = tap.split(".")[0]
        if (
            not set(nets[parent + ".tck_muxed"]) <= cones["CLK"]
            or not set(nets[parent + ".trst_n_muxed"]) <= cones["ALOAD"]
        ):
            raise ValueError(f"Missing receiver mux at {tap}")
        if not set(c["Q"] + nets[tap + ".tms_i"] + straps["Q"]) <= cones["D"]:
            raise ValueError(f"Missing prestate, TMS or strap path to {dest}")
        reached = {pin for pin, cone in cones.items() if source in cone}
        if reached != {"ALOAD"}:
            raise ValueError(f"Unexpected source support at {dest}: {reached}")
        yield {
            "source": "top_earlgrey." + SOURCE,
            "dest": "top_earlgrey." + dest,
            "clock": "top_earlgrey." + parent + ".tck_muxed",
            "async_reset_n": "top_earlgrey." + parent + ".trst_n_muxed",
            "source_in_cone_at_fixed_ff_outputs": {pin: pin in reached for pin in cones},
            "source_in_strap_reset_cone": True,
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--filelist", type=Path, default=ROOT.parent / "filelists/top_earlgrey.f")
    parser.add_argument("--yosys", default="yosys")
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
        rows = list(check(json.loads((work / "net.json").read_bytes())["modules"]["top_earlgrey"]))
    print(json.dumps(rows, indent=2))


if __name__ == "__main__":
    main()
