"""Check USB TX phase and SE0 pinflip one-edge guards on flattened Earlgrey RTL."""

import argparse
import csv
import hashlib
import json
import shutil
import subprocess
from collections import Counter
from functools import cache
from pathlib import Path

ROOT = Path(__file__).resolve().parent
FILELIST = ROOT.parent / "filelists/top_earlgrey.f"
TOP = "top_earlgrey"
USB = "u_usbdev."
TX = USB + "usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_tx."
RX = USB + "usbdev_impl.u_usb_fs_nb_pe.u_usb_fs_rx."
SE0 = USB + "usbdev_impl.u_usbdev_linkstate.filter_se0."
LINK = USB + "usbdev_impl.u_usbdev_linkstate."
IOMUX = USB + "i_usbdev_iomux."
FF = {"$aldff", "$dff", "$dffe"}

TX_SOURCES = (
    USB + "u_reg.u_phy_config_eop_single_bit.q",
    *(f"{USB}u_reg.u_iso_iso_{i}.q" for i in range(12)),
)
TX_BLOCKED = (
    "byte_strobe_q",
    "data_shift_reg_q",
    "oe_q",
    "oe_shift_reg_q",
    "se0_shift_reg_q",
    "usb_se0_q",
)
TX_OPEN = (
    "bit_count_q",
    "bit_history_q",
    "crc16_q",
    "dp_eop_q",
    "out_state_q",
    "pid_q",
    "state_q",
    "usb_d_q",
)
PINFLIP_SOURCE = USB + "u_reg.u_phy_config_pinflip.q"
SE0_BANKS = ("stored_value_q", "stored_vector_q")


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


def yosys(out, name, commands):
    (out / f"{name}.ys").write_text(commands)
    with (out / f"{name}.log").open("w") as log:
        subprocess.run(
            ["yosys", "-m", "slang", "-Q", "-s", f"{name}.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=240,
        )


def check_sources(filelist):
    files = filelist.read_text().splitlines()
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        matches = [Path(f) for f in files if f.endswith("/" + suffix)]
        require(len(matches) == 1, f"Missing or duplicate source {suffix}")
        require(
            hashlib.sha256(matches[0].read_bytes()).hexdigest() == digest,
            f"Unexpected RTL in {suffix}",
        )


def elaborate(out, filelist):
    check_sources(filelist)
    net = out / "net.json"
    if not net.is_file():
        (out / "earlgrey.f").write_text(filelist.read_text())
        yosys(
            out,
            "elaborate",
            f"""read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f
flatten
write_json -noscopeinfo {net.name}
""",
        )
    return json.loads(net.read_bytes())["modules"][TOP]


def make_module(cells, inputs, outputs):
    ports = {
        **{k: {"direction": "input", "bits": v} for k, v in inputs.items()},
        **{k: {"direction": "output", "bits": v} for k, v in outputs.items()},
    }
    return {"ports": ports, "cells": cells}


def extract_and_prove(top, out):
    names = {name: n["bits"] for name, n in top["netnames"].items()}
    drivers = {}
    for key, cell in top["cells"].items():
        for pin, direction in cell["port_directions"].items():
            if direction == "output":
                for lane, bit in enumerate(cell["connections"][pin]):
                    if isinstance(bit, int):
                        drivers[bit] = (key, lane) if bit not in drivers else None

    def driver(bit):
        key, lane = drivers[bit]
        return top["cells"][key], lane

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
        return [
            x
            for k, d in cell["port_directions"].items()
            if d == "input"
            for x in p[k]
        ]

    ports = {
        b for p in top["ports"].values() if p["direction"] == "input" for b in p["bits"]
    }

    # --- Verify receiver 48 MHz clock and reset ---
    bp_ff = top["cells"][f"$driver${RX}bit_phase_q"]
    usb_clk = stem(bp_ff["connections"]["CLK"][0])
    usb_aload = stem(bp_ff["connections"]["ALOAD"][0])
    require(
        bp_ff["type"] == "$aldff" and int(bp_ff["parameters"]["CLK_POLARITY"], 2) == 1,
        "Unexpected bit_phase_q FF",
    )

    tx_src_bits = {}
    tx_src_word = []
    for src in TX_SOURCES:
        q = names[src]
        require(len(q) == 1, f"Unexpected source width {src}")
        ff, lane = driver(q[0])
        require(
            ff["type"] == "$aldff"
            and ff["connections"]["Q"][lane] == q[0]
            and stem(ff["connections"]["CLK"][0]) != usb_clk,
            f"Unexpected TX source FF {src}",
        )
        tx_src_bits[q[0]] = src
        tx_src_word.append(q[0])

    pinflip_q = names[PINFLIP_SOURCE]
    require(len(pinflip_q) == 1, "Unexpected pinflip width")
    pf_ff, pf_lane = driver(pinflip_q[0])
    require(
        pf_ff["type"] == "$aldff"
        and pf_ff["connections"]["Q"][pf_lane] == pinflip_q[0]
        and stem(pf_ff["connections"]["CLK"][0]) != usb_clk,
        "Unexpected pinflip source FF",
    )

    def reach(source_map, stops):
        @cache
        def walk(x):
            if not isinstance(x, int) or x in ports:
                return frozenset()
            if x in stops:
                return frozenset((stops[x],))
            if x in source_map:
                return frozenset((source_map[x],))
            return frozenset().union(*(walk(y) for y in deps(x)))

        return lambda seq: frozenset().union(*(walk(x) for x in seq))

    tx_raw = reach(tx_src_bits, {})
    require(
        not tx_raw(
            bp_ff["connections"]["CLK"]
            + bp_ff["connections"]["ALOAD"]
            + bp_ff["connections"]["AD"]
        ),
        "TX source support on bit_phase_q clock/reset",
    )

    pkt_start = [stem(b) for b in names[TX + "pkt_start_i"]]
    bit_strobe = [stem(b) for b in names[TX + "bit_strobe_i"]]
    pid_i = [stem(b) for b in names[TX + "pid_i"]]
    require(len(pkt_start) == 1 and len(bit_strobe) == 1, "Unexpected TX control widths")
    require(tx_raw(pkt_start) == set(TX_SOURCES), "Missing TX source at pkt_start_i")
    require(not tx_raw(bit_strobe), "Unexpected TX source at bit_strobe_i")
    tx_via = reach(
        tx_src_bits,
        {pkt_start[0]: "pkt_start_i"} | {b: "pid_i" for b in pid_i},
    )

    # Enumerate all 20 named FF banks under u_usb_fs_tx.
    rows = []
    tx_ff_map = {}
    for key, cell in sorted(top["cells"].items()):
        if not key.startswith("$driver$" + TX) or cell["type"] not in FF:
            continue
        full = key.removeprefix("$driver$")
        short = full.removeprefix(TX)
        p = cell["connections"]
        require(
            stem(p["CLK"][0]) == usb_clk
            and "ALOAD" in p
            and stem(p["ALOAD"][0]) == usb_aload
            and int(cell["parameters"]["CLK_POLARITY"], 2) == 1,
            f"Mismatched clock/reset at {full}",
        )
        require(
            not tx_raw(p["CLK"] + p["ALOAD"] + p["AD"]),
            f"TX source support on clock/reset at {full}",
        )
        tx_ff_map[short] = cell
        srcs = tx_raw(p["D"])
        if not srcs:
            status, via = "absent", frozenset()
        else:
            require(srcs == set(TX_SOURCES), f"Partial TX source reach at {full}")
            via = tx_via(p["D"])
            if short in TX_BLOCKED:
                require(via == {"pkt_start_i"}, f"Unexpected bypass into {full}: {via}")
                status = "blocked"
            else:
                require(short in TX_OPEN, f"Unexpected open TX bank {full}")
                status = "open"
        for src in TX_SOURCES:
            rows.append(
                {
                    "group": "usb_tx",
                    "source": f"{TOP}.{src}",
                    "dest": f"{TOP}.{full}",
                    "proof": status,
                    "structural": bool(srcs),
                    "controls": " ".join(sorted(via)) if status == "blocked" else "",
                    "width": len(p["Q"]),
                }
            )

    # Enumerate both named FF banks under filter_se0.
    pf_raw = reach({pinflip_q[0]: PINFLIP_SOURCE}, {})
    se0_ff_map = {}
    for short in SE0_BANKS:
        full = SE0 + short
        cell = top["cells"]["$driver$" + full]
        p = cell["connections"]
        require(
            cell["type"] == "$aldff"
            and stem(p["CLK"][0]) == usb_clk
            and stem(p["ALOAD"][0]) == usb_aload
            and int(cell["parameters"]["CLK_POLARITY"], 2) == 1,
            f"Mismatched clock/reset at {full}",
        )
        require(
            not pf_raw(p["CLK"] + p["ALOAD"] + p["AD"]),
            f"Pinflip support on clock/reset at {full}",
        )
        require(pf_raw(p["D"]) == {PINFLIP_SOURCE}, f"Missing pinflip path at {full}")
        se0_ff_map[short] = cell
        rows.append(
            {
                "group": "usb_se0",
                "source": f"{TOP}.{PINFLIP_SOURCE}",
                "dest": f"{TOP}.{full}",
                "proof": "split_sensitive",
                "structural": True,
                "controls": "line_se0_raw",
                "width": len(p["Q"]),
            }
        )

    require(
        Counter((r["group"], r["proof"]) for r in rows)
        == {
            ("usb_tx", "blocked"): 78,
            ("usb_tx", "open"): 104,
            ("usb_tx", "absent"): 78,
            ("usb_se0", "split_sensitive"): 2,
        },
        f"Unexpected USB guard population: {Counter((r['group'], r['proof']) for r in rows)}",
    )

    # --- Extract cones and run SAT proofs ---
    def cone(roots, cuts, forbid_sources):
        todo = [b for b in roots if isinstance(b, int)]
        seen, cells, shared_bits = set(), {}, set()
        while todo:
            bit = todo.pop()
            if isinstance(bit, str) or bit in seen:
                continue
            seen.add(bit)
            if bit in cuts:
                continue
            require(bit not in forbid_sources, f"Unexpected source bit {bit} outside cut")
            if bit in ports:
                shared_bits.add(bit)
                continue
            d = drivers.get(bit)
            if d is None:
                raise ValueError(f"Missing driver at bit {bit}")
            cname, lane = d
            cell = top["cells"][cname]
            kind = cell["type"]
            if kind in FF:
                shared_bits.add(bit)
                continue
            pins = cell["connections"]
            if kind == "$buf":
                todo.append(pins["A"][lane])
                cells[cname] = cell
                continue
            if cname in cells:
                continue
            require(
                not kind.startswith("$mem") and not kind.startswith("$dlatch"),
                f"Unsupported cell {kind} in cone",
            )
            cells[cname] = cell
            for p, pdir in cell["port_directions"].items():
                if pdir == "input":
                    todo.extend(pins[p])
        trimmed = {}
        for cname, cell in cells.items():
            if cell["type"] == "$buf":
                pins = cell["connections"]
                lanes = [
                    i
                    for i, y in enumerate(pins["Y"])
                    if y in seen and y not in cuts and y not in ports
                ]
                if not lanes:
                    continue
                trimmed[cname] = dict(
                    cell,
                    parameters={**cell["parameters"], "WIDTH": f"{len(lanes):032b}"},
                    connections={p: [v[i] for i in lanes] for p, v in pins.items()},
                )
            else:
                trimmed[cname] = cell
        return trimmed, shared_bits

    # 1) USB TX front (src -> pkt_start, bit_strobe) and back (pkt_start, bit_strobe -> 6 blocked + state_q)
    front_cells, front_sh = cone(
        pkt_start + bit_strobe, set(tx_src_word), set(tx_src_bits)
    )
    back_outs = {
        "byte_strobe_d": tx_ff_map["byte_strobe_q"]["connections"]["D"],
        "data_shift_d": tx_ff_map["data_shift_reg_q"]["connections"]["D"],
        "oe_d": tx_ff_map["oe_q"]["connections"]["D"],
        "oe_shift_d": tx_ff_map["oe_shift_reg_q"]["connections"]["D"],
        "se0_shift_d": tx_ff_map["se0_shift_reg_q"]["connections"]["D"],
        "usb_se0_d": tx_ff_map["usb_se0_q"]["connections"]["D"],
        "state_d": tx_ff_map["state_q"]["connections"]["D"],
    }
    back_cuts = {pkt_start[0], bit_strobe[0]}
    back_cells, back_sh = cone(
        [b for w in back_outs.values() for b in w], back_cuts, set(tx_src_bits)
    )
    next_bit = max(drivers) + 1
    tx_mods, tx_shared = share_undef(
        {"tx_front": front_cells, "tx_back": back_cells},
        sorted(front_sh | back_sh),
        next_bit,
    )
    tx_dut = {
        "modules": {
            "tx_front": make_module(
                tx_mods["tx_front"],
                {"shared": tx_shared, "src": tx_src_word},
                {"pkt_start": pkt_start, "bit_strobe": bit_strobe},
            ),
            "tx_back": make_module(
                tx_mods["tx_back"],
                {"shared": tx_shared, "pkt_start": pkt_start, "bit_strobe": bit_strobe},
                back_outs,
            ),
        }
    }
    (out / "tx_dut.json").write_text(json.dumps(tx_dut))
    shutil.copy(ROOT / "tx_miter.sv", out / "tx_miter.sv")
    yosys(
        out,
        "tx_proof",
        f"""read_json tx_dut.json
read_verilog -sv -D SHARED_W={len(tx_shared)} tx_miter.sv
hierarchy -top tx_miter
flatten
opt -full
check -assert
sat -set-def-inputs -set force_strobe 0 -verify -prove diff_any_blocked 0
sat -set-def-inputs -set force_strobe 0 -falsify -prove diff_state 0 -dump_json tx_open_state.json
sat -set-def-inputs -set force_strobe 0 -falsify -prove diff_pkt_start 0 -dump_json tx_pkt_start.json
sat -set-def-inputs -set force_strobe 1 -falsify -prove diff_all_blocked 0 -dump_json tx_overlap.json
""",
    )
    tx_log = (out / "tx_proof.log").read_text()
    require(
        tx_log.count("SAT proof finished - no model found: SUCCESS!") == 1
        and tx_log.count("SAT proof finished - model found: FAIL!") == 3,
        "Incomplete USB TX SAT proof results",
    )
    for wname, sig in (
        ("tx_open_state.json", "diff_state"),
        ("tx_pkt_start.json", "diff_pkt_start"),
        ("tx_overlap.json", "diff_all_blocked"),
    ):
        require(
            any(
                v["name"] == sig and v["wave"].startswith("1")
                for v in json.loads((out / wname).read_bytes())["signal"]
            ),
            f"Missing witness assertion for {sig} in {wname}",
        )

    # 2) USB filter_se0 pinflip symmetry miter (verify ALL shared leaves are local 48 MHz FFs!)
    se0_outs = {
        "stored_value_d": se0_ff_map["stored_value_q"]["connections"]["D"],
        "stored_vector_d": se0_ff_map["stored_vector_q"]["connections"]["D"],
        "usb_dp": names[LINK + "usb_dp_i"],
    }
    se0_cells, se0_sh = cone(
        [b for w in se0_outs.values() for b in w], set(pinflip_q), set(pinflip_q)
    )
    # Soundness check: every shared leaf in filter_se0 must be a local clk_48mhz FF with matching ALOAD.
    for bit in se0_sh:
        require(bit not in ports, f"Unexpected primary input {bit} in filter_se0 cone")
        ff, _ = driver(bit)
        p = ff["connections"]
        require(
            ff["type"] == "$aldff"
            and stem(p["CLK"][0]) == usb_clk
            and stem(p["ALOAD"][0]) == usb_aload,
            f"Non-local FF {bit} in filter_se0 cone",
        )
    se0_mods, se0_shared = share_undef(
        {"se0_cone": se0_cells}, sorted(se0_sh), next_bit + 10000
    )
    # Split only the select at the DN mux, after the last shared buffer.
    def pin_mux(pin):
        (output,) = names[LINK + pin]
        name, _ = drivers[stem(output)]
        cell = se0_mods["se0_cone"][name]
        pins = cell["connections"]
        require(
            cell["type"] == "$mux"
            and len(pins["Y"]) == 1
            and [stem(bit) for bit in pins["S"]] == pinflip_q,
            f"Expected pinflip mux on {pin}",
        )
        return name, cell

    _, dp = pin_mux("usb_dp_i")
    dn_name, dn = pin_mux("usb_dn_i")
    require(
        dp["connections"]["A"] == dn["connections"]["B"]
        and dp["connections"]["B"] == dn["connections"]["A"],
        "Expected complementary DP and DN routes",
    )
    dn_select = [max(next_bit, *se0_shared) + 1]
    split_cells = se0_mods["se0_cone"].copy()
    split_cells[dn_name] = dict(dn, connections=dict(dn["connections"], S=dn_select))
    se0_dut = {
        "modules": {
            "se0_cone": make_module(
                se0_mods["se0_cone"],
                {"shared": se0_shared, "pinflip": pinflip_q},
                se0_outs,
            ),
            "se0_split": make_module(
                split_cells,
                {"shared": se0_shared, "pinflip": pinflip_q, "pinflip_dn": dn_select},
                se0_outs,
            )
        }
    }
    (out / "se0_dut.json").write_text(json.dumps(se0_dut))
    shutil.copy(ROOT / "se0_miter.sv", out / "se0_miter.sv")
    yosys(
        out,
        "se0_proof",
        f"""read_json se0_dut.json
read_verilog -sv -D SHARED_W={len(se0_shared)} se0_miter.sv
hierarchy -top se0_miter
flatten
opt -full
check -assert
sat -set-def-inputs -verify -prove diff_any 0
sat -set-def-inputs -falsify -prove diff_dp 0 -dump_json se0_pinflip_sens.json
sat -set-def-inputs -set pinflip_a 0 -set pinflip_b 1 -falsify -prove split_both 0 -show-inputs -show-outputs -dump_json se0_split_01.json
sat -set-def-inputs -set pinflip_a 1 -set pinflip_b 0 -falsify -prove split_both 0 -show-inputs -show-outputs -dump_json se0_split_10.json
""",
    )
    se0_log = (out / "se0_proof.log").read_text()
    require(
        se0_log.count("SAT proof finished - no model found: SUCCESS!") == 1
        and se0_log.count("SAT proof finished - model found: FAIL!") == 3,
        "Incomplete USB SE0 SAT proof results",
    )
    require(
        any(
            v["name"] == "diff_dp" and v["wave"].startswith("1")
            for v in json.loads((out / "se0_pinflip_sens.json").read_bytes())["signal"]
        ),
        "Missing pinflip sensitivity witness on usb_dp_i",
    )
    for a, b in ("01", "10"):
        witness = out / f"se0_split_{a}{b}.json"
        signals = json.loads(witness.read_bytes())["signal"]
        bits = {s["name"]: s["wave"][0] for s in signals}
        require(
            (bits["pinflip_a"], bits["pinflip_b"]) == (a, b)
            and bits["split_both"] == "1"
            and bits["diff_any"] == "0",
            f"Invalid split-arrival witness in {witness.name}",
        )

    with (out / "endpoints.csv").open("w", newline="") as f:
        writer = csv.DictWriter(
            f,
            fieldnames=["group", "source", "dest", "proof", "structural", "controls", "width"],
            lineterminator="\n",
        )
        writer.writeheader()
        writer.writerows(rows)
    return rows


def generate(out, filelist=FILELIST):
    out.mkdir(parents=True, exist_ok=True)
    (out / "endpoints.csv").unlink(missing_ok=True)
    top = elaborate(out, filelist)
    return extract_and_prove(top, out)


def compare(rows, report_path):
    crossings = json.loads(report_path.read_bytes())["crossings"]
    by_pair = {}
    for row in crossings:
        by_pair.setdefault((row["source"], row["dest"]), []).append(row)
    counts = Counter()
    for row in rows:
        matches = by_pair.get((row["source"], row["dest"]), [])
        if row["proof"] == "absent":
            outcome = "absent" if not matches else "extra"
        elif len(matches) != 1:
            outcome = "miss" if not matches else "ambiguous"
        else:
            hc = matches[0].get("hold_check") or {}
            outcome = "reported"
            if hc.get("status") == "proven" and "at this edge" in hc.get("reason", ""):
                outcome = "false_exclusion" if row["proof"] == "split_sensitive" else "excluded"
        counts[(row["group"], row["proof"], outcome)] += 1
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--filelist", type=Path, default=FILELIST)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    rows = generate(args.output, args.filelist)
    if args.report:
        counts = compare(rows, args.report)
        for key, value in sorted(counts.items()):
            print(f"{key[0]:8s} {key[1]:8s} {key[2]:10s} {value}")


if __name__ == "__main__":
    main()
