"""Check Ibex one-edge guard exclusions directly on a flattened Earlgrey netlist."""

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
CORE = "u_rv_core_ibex.u_core.u_ibex_core."
ID = CORE + "id_stage_i."
OTP = "u_otp_ctrl.gen_partitions[2].gen_buffered.u_part_buf."
SOURCES = (
    OTP + "dout_gate_q",
    OTP + "u_otp_ctrl_ecc_reg.data_q",
    "u_lc_ctrl.u_lc_ctrl_fsm.u_lc_ctrl_signal_decode.u_prim_lc_sender_hw_debug_en.u_prim_flop.q_o",
)
BANKS = ("csr_op_en", "perf_iside_wait", "perf_mul_wait", "perf_div_wait")


def require(ok, message):
    if not ok:
        raise ValueError(message)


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

    def inputs(bit, kind):
        cell, _ = driver(stem(bit))
        require(
            cell["type"] == kind and len(cell["connections"]["Y"]) == 1,
            f"Expected {kind}",
        )
        return [stem(x) for k in ("A", "B") for x in cell["connections"].get(k, [])]

    def deps(bit):
        cell, i = driver(bit)
        kind, p = cell["type"], cell["connections"]
        if kind in ("$aldff", "$dff", "$dffe"):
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
            # Fixed pre-edge memory contents. No asynchronous write-through.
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
    source_bits = {}
    for name, width in zip(SOURCES, (8, 1920, 4), strict=True):
        require(len(names[name]) == width, name)
        for bit in names[name]:
            ff, i = driver(bit)
            require(ff["type"] == "$aldff" and ff["connections"]["Q"][i] == bit, name)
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

    # Every source must reach the stall. No source can bypass it to reach
    # either final gate or bypass the final gates on the way to any D pin.
    raw = paths({})
    stall = stem(one(ID + "stall_mem"))
    valid = stem(one(ID + "instr_valid_i"))
    load = stem(one(ID + "lsu_req_dec"))
    access = stem(one(ID + "csr_access_o"))
    done = stem(one(ID + "lsu_req_done_i"))
    require(raw([done]) == set(SOURCES), "Unexpected source population")
    valid_gate, request = inputs(stall, "$and")
    outstanding, terms = inputs(request, "$or")
    lsu, neg = inputs(terms, "$and")
    require(
        (valid_gate, lsu, inputs(neg, "$not")) == (valid, load, [done]),
        "Stall terms changed",
    )
    require(not raw([valid, load, access, outstanding]), "Dependent guard")
    gates = {stem(one(CORE + name)): name for name in BANKS}
    through_stall = paths({stall: "stall"})
    for bit, gate in gates.items():
        require(through_stall([bit]) == {"stall"}, f"Stall bypass at {gate}")
    a, _ = inputs(one(CORE + "csr_op_en"), "$and")
    require(access in inputs(a, "$and"), "Missing CSR guard")
    _, n = inputs(one(CORE + "perf_iside_wait"), "$and")
    require(inputs(n, "$not") == [valid], "Missing instruction-valid guard")
    capture = paths(gates)
    rows = []
    clock = stem(one(CORE + "clk_i"))
    for name, q in names.items():
        if not (
            name.startswith(CORE + "cs_registers_i.")
            or name
            == CORE + "if_stage_i.gen_dummy_instr.dummy_instr_i.dummy_instr_seed_q"
        ):
            continue
        if not q or not drivers.get(q[0]):
            continue
        ff, _ = driver(q[0])
        p = ff["connections"]
        if ff["type"] != "$aldff" or q != p["Q"]:
            continue
        require(
            stem(p["CLK"][0]) == clock
            and int(ff["parameters"]["CLK_POLARITY"], 2) == 1,
            name,
        )
        require(
            not raw(p["CLK"] + p["ALOAD"] + p["AD"]),
            f"Clock or reset support at {name}",
        )
        via = capture(p["D"])
        require(via <= set(BANKS), f"Uncovered path to {name}")
        status = "absent" if not via else "blocked" if via <= set(BANKS[:2]) else "open"
        for src in SOURCES:
            rows.append(
                {
                    "source": f"{TOP}.{src}",
                    "dest": f"{TOP}.{name}",
                    "proof": status,
                    "structural": bool(via),
                    "controls": " ".join(sorted(via)),
                    "width": len(q),
                }
            )
    require(
        Counter(r["proof"] for r in rows) == {"absent": 12, "blocked": 180, "open": 6},
        "Changed target set",
    )

    # Retain the original decoder logic, cutting only at FF outputs and
    # shared ROM data. Identical local state drives all arrivals.
    outputs = {
        "access": access,
        "load": load,
        "mul": stem(one(ID + "mult_en_dec")),
        "divi": stem(one(ID + "div_en_dec")),
    }
    interfaces = {
        name: {"direction": "output", "bits": [bit]} for name, bit in outputs.items()
    }
    todo = list(outputs.values())
    selected = {}
    leaves = set()
    while todo:
        x = todo.pop()
        if not isinstance(x, int):
            continue
        key, _ = drivers[x]
        if key in selected:
            continue
        c = top["cells"][key]
        if c["type"] in ("$dff", "$aldff", "$memrd_v2"):
            require(not raw([x]), "Foreign decoder input")
            if c["type"] != "$memrd_v2":
                require(
                    stem(c["connections"]["CLK"][0]) == clock, "Foreign decoder clock"
                )
            leaves.add(x)
        else:
            selected[key] = c
            todo.extend(
                b
                for k, d in c["port_directions"].items()
                if d == "input"
                for b in c["connections"][k]
            )
    require(len(leaves) == 75, "Unexpected decoder inputs")
    interfaces["controls"] = {"direction": "input", "bits": sorted(leaves)}
    cut = {"ports": interfaces, "cells": selected, "netnames": {}}
    (out / "decoder.json").write_text(json.dumps({"modules": {"decoder": cut}}))
    return rows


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
    for name in ("endpoints.csv", "observations.csv"):
        (out / name).unlink(missing_ok=True)


def prove(out):
    clear(out)
    (out / "miter.sv").write_bytes((ROOT / "miter.sv").read_bytes())
    with (out / "proof.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-T", "-s", str(ROOT / "guard.ys")],
            cwd=out,
            check=True,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=60,
        )
    text = (out / "proof.log").read_text()
    require(
        text.count("SAT proof finished - no model found: SUCCESS!") == 1
        and text.count("SAT solving finished - model found:") == 4,
        "Missing proof or control witness",
    )


def generate(out):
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
        rows = extract(top, out)
        del top
    prove(out)
    write(out / "endpoints.csv", rows)
    return rows


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--report", type=Path)
    args = cli.parse_args()
    rows = generate(args.output)
    print(Counter(r["proof"] for r in rows))
    if args.report:
        matches = compare(rows, json.loads(args.report.read_bytes())["crossings"])
        write(args.output / "observations.csv", matches)
        print(Counter((r["proof"], r["result"]) for r in matches))


if __name__ == "__main__":
    main()
