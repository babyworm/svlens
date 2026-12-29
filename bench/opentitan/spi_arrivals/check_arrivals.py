"""Check reconvergent SPI paths under two orders of one named Boolean change."""

import argparse
import csv
import json
import subprocess
import sys
from collections import defaultdict
from itertools import count
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.cdc_structural.routes.fsm_influence import check_fsm
from bench.opentitan.spi_fsm import check_spi

TOP = check_spi.TOP
PRE = {"en_i": 1, "rst_ni": 1, "Q_spi_host_st_q": 1, "Q_csnlead_q": 4, "Q_lead_cntr_q": 1}


def labels():
    grouped = defaultdict(dict)
    with (HERE / "labels.csv").open() as stream:
        for row in csv.DictReader(stream):
            design, pair = row["design"], (row["source"], row["dest"])
            choices = row["split_bits"].split()
            step = row["step_early"]
            if pair in grouped[design] or len(set(choices)) != len(choices):
                raise ValueError(f"Duplicate label for {design} {pair}")
            if step not in (("0", "1") if design == TOP else ("",)) or (step == "1" and not choices):
                raise ValueError(f"Invalid step label for {design} {pair}")
            grouped[design][pair] = choices, step == "1"
    return dict(grouped)


def original(tmp, checkout, yosys):
    files = check_spi.stage(checkout, tmp)
    command = (f"read_slang --single-unit --top {TOP} {' '.join(files)}; "
               "expose w:csaat_q; opt_clean; check -assert; write_json spi.json")
    subprocess.run([yosys, "-q", "-m", "slang", "-p", command], cwd=tmp, check=True, timeout=60)
    module = json.loads((tmp / "spi.json").read_bytes())["modules"][TOP]
    pairs = check_spi.labels()
    check_spi.cut(module, pairs)
    return module, {pair for pair, (path, live) in pairs.items() if path and not live}


def local_snapshots(tmp, yosys, inputs):
    # Independently check the complete pre/post snapshots on the uncut FSM.
    # The only command sets csnlead[10:7] to four.
    script = ["read_json spi.json", "async2sync", "opt_clean", "check -assert"]
    fixed = " ".join(f"-set {n} {PRE.get(n, 0)}" for n in inputs if not n.startswith("Q_") and n != "clk_i")
    for depth, lead in ((6, 1), (7, 0)):
        state = PRE | {"Q_lead_cntr_q": lead}
        checks = " ".join(f"-prove {n[2:]} {state.get(n, 0)}" for n in inputs if n.startswith("Q_"))
        script.append(f"sat -verify -set-def-inputs -seq {depth} -prove-skip {depth - 1} {fixed} "
                      f"-set-at 1 rst_ni 0 -set-at 2 command_valid_i 1 -set-at 2 command_i {4 << 7} {checks}")
    subprocess.run([yosys, "-q", "-p", "; ".join(script)], cwd=tmp, timeout=60, check=True)


def reduced(rtl, labels):
    module, _ = check_fsm.lower(rtl)
    for key, cell in list(module["cells"].items()):
        if cell["type"] != "$dff":
            continue
        pins = cell["connections"]
        name, = (n for n, net in module["netnames"].items()
                 if n.endswith("_q") and not net["hide_name"] and net["bits"] == pins["Q"])
        for pin, direction in (("Q", "input"), ("D", "output")):
            module["ports"][pin + "_" + name] = {"direction": direction, "bits": pins[pin]}
        del module["cells"][key]
    return module, {(s, "event_q") for s, (_, path, live) in labels.items() if path and not live}


def instrument(module):
    # Hold one named output bit, including all its fanout. Aliases share the same site.
    module["attributes"].pop("top", None)
    cells = module["cells"]
    drivers = {bit: (cell, i) for cell in cells.values() for i, bit in enumerate(cell["connections"]["Y"])}
    names = {}
    for name, net in sorted(module["netnames"].items()):
        if net["hide_name"] or name.startswith(("D_", "Q_")):
            continue
        for i, bit in enumerate(net["bits"]):
            if bit in drivers:
                names.setdefault(bit, name if len(net["bits"]) == 1 else f"{name}[{i}]")
    buses = [net["bits"] for net in module["netnames"].values()]
    buses.extend(bits for cell in cells.values() for bits in cell["connections"].values())
    ids = count(1 + max(b for bits in buses for b in bits if isinstance(b, int)))
    select, value = ([next(ids) for _ in names] for _ in range(2))
    for key, direction, bits in [("select_i", "input", select), ("value_i", "input", value),
                                 ("taps_o", "output", list(names))]:
        module["ports"][key] = {"direction": direction, "bits": bits}
        module["netnames"][key] = {"bits": bits, "hide_name": 0, "attributes": {}}
    for i, bit in enumerate(names):
        driver, index = drivers[bit]
        raw = next(ids)
        driver["connections"]["Y"][index] = raw
        cells[f"delay_{i}"] = {
            "type": "$mux", "parameters": {"WIDTH": f"{1:032b}"}, "attributes": {}, "hide_name": 0,
            "port_directions": {"A": "input", "B": "input", "S": "input", "Y": "output"},
            "connections": {"A": [raw], "B": [value[i]], "S": [select[i]], "Y": [bit]},
        }
    return list(names.values())


def model(module, rows, is_spi):
    """Use two settled copies and two copies that see the selected bit early or late."""
    inputs = {n: len(p["bits"]) for n, p in module["ports"].items() if p["direction"] == "input"}
    sites = instrument(module)
    if len(sites) != (122 if is_spi else 5):
        raise ValueError(f"Unexpected number of distinct named output bits: {len(sites)}")
    sources = sorted({s for s, _ in rows})
    regs = sorted(n[2:] for n in inputs if n.startswith("Q_"))
    count_sites = len(sites)
    params = [f"input [{w-1}:0] {n}" for n, w in inputs.items()]
    params += ["input [7:0] src, flip, site", "output bad, step_ok", f"output [{2 * len(rows) + 1}:0] observations",
               f"output [{len(rows) - 1}:0] early, late"]
    if is_spi:
        params += ["output [3:0] byte_d, sample_d"]
    lines = ["module probe(" + ", ".join(params) + ");",
             f"wire [{count_sites-1}:0] mask = {count_sites}'b1 << site;"]
    for n in regs:
        w = inputs["Q_" + n]
        toggle = f" ^ (src == {sources.index(n)} ? ({w}'b1 << flip) : {w}'b0)" if n in sources else ""
        lines.append(f"wire [{w-1}:0] next_{n} = Q_{n}{toggle};")

    inputs_only = [f".{n}({n})" for n in inputs if not n.startswith("Q_")]
    for copy, future, tap in (("pre", False, ""), ("post", True, ""),
                              ("fast", False, "post"), ("slow", True, "pre")):
        lines.append(f"wire [{count_sites-1}:0] tap_{copy};")
        zero = f"{count_sites}'b0"
        args = inputs_only + [f".taps_o(tap_{copy})", f".select_i({'mask' if tap else zero})",
                              f".value_i({'tap_' + tap if tap else zero})"]
        for n in regs:
            d = f"{copy}_{n}"
            lines.append(f"wire [{inputs['Q_' + n]-1}:0] {d};")
            args.extend([f".Q_{n}({'next_' if future else 'Q_'}{n})", f".D_{n}({d})"])
        lines.append(f"cone u_{copy}(" + ", ".join(args) + ");")
    lines.append("assign step_ok = " + " && ".join(f"(pre_{n} == next_{n})" for n in regs) + ";")
    checks = []
    for i, ((src, dst), (bits, step)) in enumerate(rows.items()):
        active = f"(src == {sources.index(src)})"
        allowed = " || ".join(f"site == {sites.index(bit)}" for bit in bits) or "1'b0"
        lines.append(f"assign early[{i}] = {active} && (fast_{dst} != pre_{dst});")
        lines.append(f"assign late[{i}] = {active} && (slow_{dst} != pre_{dst});")
        checks.extend([f"({active} && (post_{dst} != pre_{dst}))",
                       f"((early[{i}] || late[{i}]) && !({allowed}))"])
        if is_spi:
            checks.append(f"(step_ok && late[{i}])")
            if not step:
                checks.append(f"(step_ok && early[{i}])")
    lines.append("assign bad = " + " || ".join(checks) + ";")
    lines.append("assign observations = {bad, step_ok, early, late};")
    if is_spi:
        for output, dst in (("byte_d", "byte_starting_cpha1"), ("sample_d", "sample_en_q")):
            lines.append(f"assign {output} = {{pre_{dst}, fast_{dst}, slow_{dst}, post_{dst}}};")
    lines.append("endmodule")
    return "\n".join(lines), inputs, sites, sources


def verify(tmp, yosys, name, module, expected, rows):
    if expected != rows.keys():
        raise ValueError(f"{name} must cover exactly the structurally present, functionally inert pairs")
    if not expected:
        return
    rtl, inputs, sites, sources = model(module, rows, name == TOP)
    (tmp / "cone.json").write_text(json.dumps({"modules": {"cone": module}}))
    (tmp / "probe.sv").write_text(rtl)
    script = ["read_json cone.json", "read_verilog -sv probe.sv", "prep -top probe -flatten", "check -assert"]
    sat = "sat -set-def-inputs" + (" -set rst_ni 1" if name == TOP else "")
    # No input may leave any comparison undefined.
    script.extend([f"log -stderr {name} exclusions", f"{sat} -verify -set-any-undef observations -prove 1 0",
                   f"{sat} -verify -prove bad 0"])
    for i, ((src, dst), (bits, step)) in enumerate(rows.items()):
        for bit in bits:
            script.append(f"log -stderr {name} {src} -> {dst} split at {bit}")
            base = f"{sat} -set src {sources.index(src)} -set site {sites.index(bit)} -falsify"
            for order in ("early", "late"):
                script.append(f"{base} -set-def {order} -prove {order}[{i}] 0")
            if step:
                script.append(f"{base} -set-def early -set step_ok 1 -prove early[{i}] 0")
    if name == TOP:
        local_snapshots(tmp, yosys, inputs)
        values = " ".join(f"-set {n} {PRE.get(n, 0)}" for n in inputs)
        script.append("log -stderr WaitLead one-to-zero counter example")
        script.append(f"sat -verify -set-def-inputs {values} -set src {sources.index('lead_cntr_q')} "
                      f"-set flip 0 -set site {sites.index('state_changing')} "
                      "-prove step_ok 1 -prove byte_d 4'b0100 -prove sample_d 4'b0100")
    (tmp / "prove.ys").write_text("\n".join(script) + "\n")
    run = subprocess.run([yosys, "-q", "-s", "prove.ys"], cwd=tmp, stderr=subprocess.PIPE,
                         timeout=120, text=True, check=False)
    if run.returncode:
        raise ValueError("Arrival check failed\n" + "\n".join(run.stderr.splitlines()[-3:]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, default=HERE.parent / ".ot-src")
    args = parser.parse_args()
    yosys = check_spi.executable("yosys")
    grouped = labels()
    with TemporaryDirectory() as directory:
        tmp = Path(directory)
        design = grouped.pop(TOP)
        verify(tmp, yosys, TOP, *original(tmp, args.checkout, yosys), design)
        print(f"SPI host: {sum(bool(bits) for bits, _ in design.values())}/{len(design)} pairs with "
              f"a split witness, {sum(step for _, step in design.values())} on an isolated FF update")
        total, found = 0, 0
        for name, rtl, baseline in check_fsm.cases():
            if not name.endswith("_sync"):
                continue
            variant = name.removesuffix("_sync")
            rows = grouped.pop(variant, {})
            verify(tmp, yosys, variant, *reduced(rtl, baseline), rows)
            total += len(rows)
            found += sum(bool(bits) for bits, _ in rows.values())
        if grouped:
            raise ValueError(f"Unknown reduced cases {list(grouped)}")
        print(f"Reductions: {found}/{total} inert FF pairs with a split witness")


if __name__ == "__main__":
    main()
