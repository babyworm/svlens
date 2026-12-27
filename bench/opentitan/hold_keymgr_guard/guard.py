"""Check keymgr one-edge guard exclusions directly on a flattened Earlgrey netlist."""

import argparse
import csv
import hashlib
import json
import subprocess
import tempfile
from collections import Counter
from functools import cache
from pathlib import Path

ROOT = Path(__file__).resolve().parent
FILELIST = ROOT.parent / "filelists/top_earlgrey.f"
TOP = "top_earlgrey"
CORE = "u_keymgr."
OTP = "u_otp_ctrl.gen_partitions[2].gen_buffered.u_part_buf."
SOURCES = (
    OTP + "dout_gate_q",
    OTP + "u_otp_ctrl_ecc_reg.data_q",
    "u_lc_ctrl.u_lc_ctrl_fsm.u_lc_ctrl_signal_decode.u_prim_flo_keymgr_div.q_o",
)
FF = {"$aldff", "$dff", "$dffe"}
GATES = (
    "u_ctrl.next_state",
    "u_ctrl.data_valid_o",
    "u_ctrl.error_o",
)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def share_undef(modules, shared, next_bit):
    """Turn RTL don't-care inputs into shared free bits across both miter copies."""
    extra = list(shared)
    updated = {}
    for mod_name, cells in modules.items():
        mod_cells = {}
        for name, cell in cells.items():
            pins = cell["connections"]
            copied = None
            for port, direction in cell["port_directions"].items():
                if direction != "input":
                    continue
                values = pins[port]
                if "x" not in values:
                    continue
                if copied is None:
                    copied = {k: list(v) for k, v in pins.items()}
                for i, bit in enumerate(copied[port]):
                    if bit == "x":
                        extra.append(next_bit)
                        copied[port][i] = next_bit
                        next_bit += 1
            mod_cells[name] = (
                cell if copied is None else dict(cell, connections=copied)
            )
        updated[mod_name] = mod_cells
    return updated, extra


def extract(top, out):
    names = {name: n["bits"] for name, n in top["netnames"].items()}
    drivers = {}
    async_writes = set()
    for key, cell in top["cells"].items():
        if cell["type"].startswith("$memwr") and not int(
            cell["parameters"]["CLK_ENABLE"], 2
        ):
            async_writes.add(cell["parameters"]["MEMID"])
        for pin, direction in cell["port_directions"].items():
            if direction == "output":
                for lane, bit in enumerate(cell["connections"][pin]):
                    if isinstance(bit, int):
                        drivers[bit] = (key, lane) if bit not in drivers else None

    def driver(bit):
        key, lane = drivers[bit]
        return top["cells"][key], lane

    def one(name):
        (bit,) = names[name]
        return bit

    def stem(bit):
        while isinstance(bit, int) and drivers.get(bit):
            cell, i = driver(bit)
            if cell["type"] != "$buf":
                break
            bit = cell["connections"]["A"][i]
        return bit

    def deps(bit):
        cell, i = driver(bit)
        kind, p = cell["type"], cell["connections"]
        if kind in FF:
            return p.get("ALOAD", []) + p.get("AD", [])
        if kind in ("$buf", "$not") and len(p["A"]) == len(p["Y"]):
            return [p["A"][i]]
        if kind in ("$or", "$and", "$xor") and len(p["A"]) == len(p["B"]) == len(
            p["Y"]
        ):
            return [p["A"][i], p["B"][i]]
        if kind in ("$mux", "$bwmux"):
            return [p["A"][i], p["B"][i], p["S"][0 if kind == "$mux" else i]]
        if kind in ("$pmux", "$bmux"):
            return [
                *p.get("B", [])[i :: len(p["Y"])],
                *p["A"][i :: len(p["Y"])],
                *p["S"],
            ]
        if kind.startswith("$mem"):
            par = cell["parameters"]
            require(
                kind == "$memrd_v2"
                and par["MEMID"] not in async_writes
                and "1" not in par["TRANSPARENCY_MASK"]
                and "1" not in par["COLLISION_X_MASK"],
                "Unsupported memory read",
            )
        return [
            x for k, d in cell["port_directions"].items() if d == "input" for x in p[k]
        ]

    ports = {
        b for p in top["ports"].values() if p["direction"] == "input" for b in p["bits"]
    }
    clock = stem(one(CORE + "clk_i"))
    source_bits = {}
    for name, width in zip(SOURCES, (8, 1920, 128), strict=True):
        require(len(names[name]) == width, name)
        for bit in names[name]:
            ff, i = driver(bit)
            require(ff["type"] == "$aldff" and ff["connections"]["Q"][i] == bit, name)
            require(stem(ff["connections"]["CLK"][0]) != clock, f"Shared clock {name}")
            source_bits[bit] = name

    def paths(stops):
        @cache
        def walk(x):
            if not isinstance(x, int) or x in ports:
                return frozenset()
            if x in stops:
                return frozenset((stops[x],))
            if x in source_bits:
                return frozenset((source_bits[x],))
            return frozenset().union(*(walk(y) for y in deps(x)))

        return lambda seq: frozenset().union(*(walk(x) for x in seq))

    raw = paths({})
    invalid_in = [stem(b) for b in names[CORE + "u_kmac_if.inputs_invalid_i"]]
    require(len(invalid_in) == 4, "Unexpected inputs_invalid_i width")
    require(raw(invalid_in) == set(SOURCES), "Unexpected source population")

    state_bits = names[CORE + "u_kmac_if.state_q"]
    require(len(state_bits) == 3, "Unexpected u_kmac_if.state_q width")
    state_ff, _ = driver(state_bits[0])
    require(
        state_ff["type"] == "$aldff"
        and state_ff["connections"]["Q"] == state_bits
        and stem(state_ff["connections"]["CLK"][0]) == clock
        and int(state_ff["parameters"]["CLK_POLARITY"], 2) == 1,
        "Unexpected u_kmac_if.state_q FF",
    )
    state_aload = stem(state_ff["connections"]["ALOAD"][0])
    require(
        not raw(
            state_ff["connections"]["CLK"]
            + state_ff["connections"]["ALOAD"]
            + state_ff["connections"]["AD"]
        ),
        "Source support on u_kmac_if.state_q clock or reset",
    )

    # Every source path into u_keymgr must enter via u_kmac_if.inputs_invalid_i.
    through_in = paths({b: "invalid_in" for b in invalid_in})
    invalid_o = stem(one(CORE + "u_kmac_if.inputs_invalid_o"))
    kmac_invalid = stem(one(CORE + "u_ctrl.kmac_input_invalid_i"))
    require(invalid_o == kmac_invalid, "inputs_invalid_o mismatch")
    done_o = stem(one(CORE + "u_kmac_if.done_o"))
    kmac_done = stem(one(CORE + "u_ctrl.kmac_done_i"))
    require(done_o == kmac_done, "done_o mismatch")

    err_bits = [stem(b) for b in names[CORE + "u_ctrl.error_o"]]
    require(len(err_bits) == 4, "Unexpected error_o width")
    err_sources = [b for b in err_bits if raw([b])]
    require(err_sources == [err_bits[2]], "Unexpected error_o source bit")

    gate_bits = {
        stem(one(CORE + "u_ctrl.next_state")): "u_ctrl.next_state",
        stem(one(CORE + "u_ctrl.data_valid_o")): "u_ctrl.data_valid_o",
        err_bits[2]: "u_ctrl.error_o",
    }
    for bit, label in gate_bits.items():
        require(raw([bit]) == set(SOURCES), f"Missing source at {label}")
        require(through_in([bit]) == {"invalid_in"}, f"Bypass around inputs_invalid_i at {label}")

    capture = paths(gate_bits)
    rows = []
    for name, q in sorted(names.items()):
        if not name.startswith(CORE) or not q or not drivers.get(q[0]):
            continue
        ff, _ = driver(q[0])
        p = ff["connections"]
        if ff["type"] not in FF or q != p["Q"]:
            continue
        require(
            stem(p["CLK"][0]) == clock
            and int(ff["parameters"]["CLK_POLARITY"], 2) == 1,
            name,
        )
        require(
            not raw(p["CLK"] + p.get("ALOAD", []) + p.get("AD", [])),
            f"Clock or reset support at {name}",
        )
        if not raw(p["D"]):
            status, via = "absent", frozenset()
        else:
            require(
                through_in(p["D"]) == {"invalid_in"},
                f"Bypass around inputs_invalid_i at {name}",
            )
            via = capture(p["D"])
            if via <= set(GATES):
                require(
                    "ALOAD" in p and stem(p["ALOAD"][0]) == state_aload,
                    f"Mismatched async load on blocked FF {name}",
                )
                status = "blocked"
            else:
                require(
                    name == CORE + "u_kmac_if.inputs_invalid_q",
                    f"Unexpected open target {name}",
                )
                status = "open"
        for src in SOURCES:
            rows.append(
                {
                    "source": f"{TOP}.{src}",
                    "dest": f"{TOP}.{name}",
                    "proof": status,
                    "structural": bool(raw(p["D"])),
                    "controls": " ".join(sorted(via)) if status == "blocked" else "",
                    "width": len(q),
                }
            )
    require(
        Counter(r["proof"] for r in rows)
        == {"absent": 495, "blocked": 72, "open": 3},
        f"Changed target set: {Counter(r['proof'] for r in rows)}",
    )

    # Extract the real combinational cones of kmac_if and ctrl, cutting only
    # at inputs_invalid_i, the kmac_if->ctrl boundary, and shared pre-edge FFs.
    def cone(roots, cuts):
        todo = list(roots)
        seen = set()
        selected = {}
        leaves = set()
        while todo:
            x = todo.pop()
            if not isinstance(x, int) or x in seen:
                continue
            seen.add(x)
            if x in cuts:
                continue
            if x in ports:
                leaves.add(x)
                continue
            key, lane = drivers[x]
            c = top["cells"][key]
            kind = c["type"]
            if kind in FF:
                require(not raw([x]), f"Source FF entered cone at bit {x}")
                require(
                    not raw(
                        c["connections"]["CLK"]
                        + c["connections"].get("ALOAD", [])
                        + c["connections"].get("AD", [])
                    ),
                    f"Source reset in cone at bit {x}",
                )
                leaves.add(x)
                continue
            if kind == "$buf":
                selected[key] = c
                todo.append(c["connections"]["A"][lane])
                continue
            if key in selected:
                continue
            require(not kind.startswith("$mem"), "Memory in retained cone")
            selected[key] = c
            for k, d in c["port_directions"].items():
                if d == "input":
                    todo.extend(c["connections"][k])
        for key, c in list(selected.items()):
            if c["type"] == "$buf":
                pins = c["connections"]
                lanes = [
                    i for i, y in enumerate(pins["Y"]) if y in seen and y not in cuts
                ]
                selected[key] = dict(
                    c,
                    parameters={**c["parameters"], "WIDTH": f"{len(lanes):032b}"},
                    connections={p: [v[i] for i in lanes] for p, v in pins.items()},
                )
        return selected, leaves

    kmac_outputs = {
        "valid": [stem(one(CORE + "u_kmac_if.valid"))],
        "done": [done_o],
        "invalid_d": [stem(b) for b in names[CORE + "u_kmac_if.inputs_invalid_d"]],
        "invalid_o": [invalid_o],
    }
    ctrl_outputs = {
        "next_state": [stem(one(CORE + "u_ctrl.next_state"))],
        "data_valid": [stem(one(CORE + "u_ctrl.data_valid_o"))],
        "err_invalid": [err_bits[2]],
        "op_ack": [stem(one(CORE + "u_ctrl.op_ack"))],
    }

    kmac_cells, kmac_leaves = cone(
        [b for bits in kmac_outputs.values() for b in bits],
        set(invalid_in),
    )
    ctrl_cells, ctrl_leaves = cone(
        [b for bits in ctrl_outputs.values() for b in bits],
        {done_o, invalid_o},
    )
    shared = sorted(kmac_leaves | ctrl_leaves)
    require(not raw(shared), "Source reached shared pre-edge inputs")
    updated, shared = share_undef(
        {"kmac_if": kmac_cells, "ctrl": ctrl_cells},
        shared,
        max(drivers) + 1,
    )

    def make_module(cells, inputs, outputs):
        mod_ports = {
            name: {"direction": "input", "bits": bits} for name, bits in inputs.items()
        }
        mod_ports.update(
            {
                name: {"direction": "output", "bits": bits}
                for name, bits in outputs.items()
            }
        )
        return {"ports": mod_ports, "cells": cells, "netnames": {}}

    modules = {
        "kmac_if": make_module(
            updated["kmac_if"],
            {"shared": shared, "invalid_in": invalid_in},
            kmac_outputs,
        ),
        "ctrl": make_module(
            updated["ctrl"],
            {"shared": shared, "kmac_done": [done_o], "kmac_invalid": [invalid_o]},
            ctrl_outputs,
        ),
    }
    (out / "guard.json").write_text(json.dumps({"modules": modules}))
    # Use lane positions from this elaboration. Bit IDs can change across Yosys versions.
    return rows, len(shared), [shared.index(bit) for bit in state_bits]


def compare(rows, crossings):
    observed = {}
    for r in crossings:
        observed.setdefault((r["source"], r["dest"]), []).append(r)
    result = []
    for row in rows:
        matches = observed.get((row["source"], row["dest"]), [])
        if len(matches) > 1:
            status = "ambiguous"
        elif not matches:
            status = "absent" if row["proof"] == "absent" else "miss"
        else:
            c = matches[0]
            ruled_out = (
                (c.get("hold_check") or {}).get("status") == "proven"
                and not c["hold_check"].get("source_invariant")
                and not c["hold_check"].get("reset_invariant")
                and not c["hold_check"].get("reset_held")
                and not c["hold_check"].get("reset_masked")
                and c.get("category") == "INFO"
                and not c.get("declaration")
                and c.get("rule") == "Ac_cdc01"
                and c.get("sync_type") == "none"
            )
            status = "excluded" if ruled_out else "reported"
        result.append(dict(row, matches=len(matches), result=status))
    return result


def write(path, rows):
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
        w.writeheader()
        w.writerows(rows)


def clear(out):
    for name in ("endpoints.csv", "observations.csv", "overlap.json", "split.json", "cross_state.log"):
        (out / name).unlink(missing_ok=True)


def prove(out, width):
    clear(out)
    (out / "miter.sv").write_bytes((ROOT / "miter.sv").read_bytes())
    script = (ROOT / "guard.ys").read_text().replace("__WIDTH__", str(width))
    (out / "guard.ys").write_text(script)
    with (out / "proof.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-T", "-s", "guard.ys"],
            cwd=out,
            check=True,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=60,
        )
    text = (out / "proof.log").read_text()
    require(
        text.count("SAT proof finished - no model found: SUCCESS!") == 1
        and text.count("SAT solving finished - model found:") == 5,
        "Missing proof or control witness",
    )
    witness = json.loads((out / "overlap.json").read_bytes())
    require(
        any(
            v["name"] == "diff_err" and v["wave"].startswith("1")
            for v in witness["signal"]
        ),
        "Missing sensitized early-completion witness",
    )


def prove_cross_state(out, width, positions):
    require(len(set(positions)) == len(positions) == 3, "Expected three distinct KMAC state lanes")
    defines = [f"-D WIDTH={width}", *(f"-D S{i}={pos}" for i, pos in enumerate(positions))]
    script = (ROOT / "cross_state.ys").read_text().replace("__DEFINES__", " ".join(defines))
    (out / "cross_state.ys").write_text(script)
    (out / "cross_state.sv").write_bytes((ROOT / "cross_state.sv").read_bytes())
    with (out / "cross_state.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-T", "-s", "cross_state.ys"],
            cwd=out,
            check=True,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=60,
        )
    text = (out / "cross_state.log").read_text()
    require(
        text.count("SAT proof finished - no model found: SUCCESS!") == 1
        and text.count("SAT solving finished - model found:") == 3,
        "Missing shared-state exclusion, single-output controls or split-state overlap",
    )


def generate(out, *, cross_state=False):
    out.mkdir(exist_ok=True, parents=True)
    clear(out)
    files = FILELIST.read_text().splitlines()
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (path,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        require(
            hashlib.sha256(path.read_bytes()).hexdigest() == digest,
            f"Unreviewed input {suffix}",
        )
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        work = Path(tmp)
        (work / "earlgrey.f").symlink_to(FILELIST)
        cmd = "read_slang --top top_earlgrey --single-unit --ignore-assertions -F earlgrey.f; flatten; write_json -noscopeinfo net.json"
        subprocess.run(
            ["yosys", "-m", "slang", "-Q", "-T", "-q", "-p", cmd],
            cwd=work,
            check=True,
            timeout=180,
        )
        top = json.loads((work / "net.json").read_bytes())["modules"][TOP]
        rows, width, positions = extract(top, out)
        del top
    prove(out, width)
    if cross_state:
        prove_cross_state(out, width, positions)
    write(out / "endpoints.csv", rows)
    return rows


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--report", type=Path)
    cli.add_argument("--cross-state", action="store_true", help="Test sharing only KMAC's three state bits")
    args = cli.parse_args()
    rows = generate(args.output, cross_state=args.cross_state)
    print(Counter(r["proof"] for r in rows))
    if args.report:
        matches = compare(rows, json.loads(args.report.read_bytes())["crossings"])
        write(args.output / "observations.csv", matches)
        print(Counter((r["proof"], r["result"]) for r in matches))


if __name__ == "__main__":
    main()
