"""Check which scheduled task inputs survive lowering and unequal pin arrivals."""

import copy
import csv
import json
import re
import subprocess
import sys
import tempfile
from collections import Counter
from dataclasses import dataclass, replace
from itertools import pairwise, permutations
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bounded.check_labels import check_sat, replay
from bench.cdc_structural.tasks.priority.check_labels import cases as priority_cases
from bench.cdc_structural.tasks.priority.check_labels import check_roles


@dataclass(frozen=True)
class Capture:
    name: str
    dest: str
    p: str
    t: str
    removed: str
    solo_fixed: str
    other_fixed: str
    select_tied_solo: str
    select_tied_other: str
    data_tied_solo: str
    data_tied_other: str

    @property
    def pins(self):
        return {"p": self.p, "t": self.t}

    @property
    def conditions(self):
        return {
            "free": (self.solo_fixed, self.other_fixed),
            "select": (self.select_tied_solo, self.select_tied_other),
            "data": (self.data_tied_solo, self.data_tied_other),
        }


def cases():
    """Ignore later additions to the parent suite unless explicitly labeled here."""
    selected = {}
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            item = Capture(**row)
            allowed = {"none", "0", "1", "both"} if item.removed else {""}
            if any(value not in allowed for pair in item.conditions.values() for value in pair):
                raise ValueError(f"Invalid arrival conditions: {row}")
            receivers = selected.setdefault(item.name, {})
            if item.dest in receivers:
                raise ValueError(f"Duplicate capture {item.name}.{item.dest}")
            receivers[item.dest] = item
    for case in priority_cases():
        if case.name not in selected:
            continue
        yield case, selected.pop(case.name)
    if selected:
        raise ValueError(f"Missing parent tasks: {list(selected)}")


def yosys(tmp, script):
    return subprocess.run(
        ["yosys", "-Q", "-T", "-p", script],
        cwd=tmp,
        check=True,
        text=True,
        stdout=subprocess.PIPE,
        timeout=30,
    ).stdout


def lower(rtl, tmp, *, full):
    (tmp / "top.sv").write_text(rtl)
    commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "design -save raw"]
    stages = {"proc": "proc"}
    if full:
        stages.update(
            noopt="proc -noopt", opt="proc; opt", noabc="synth -top top -noabc", synth="synth -top top"
        )
    for stage, command in stages.items():
        commands.extend(["design -load raw", command, "check -assert", f"write_json {stage}.json"])
        if full:
            commands.append(f"write_verilog -noattr {stage}.sv")
    yosys(tmp, "; ".join(commands))
    return {stage: json.loads((tmp / f"{stage}.json").read_text()) for stage in stages}


def simulate(tmp, model, bench):
    (tmp / "tb.sv").write_text(bench)
    subprocess.run(
        ["iverilog", "-g2012", "-s", "tb", "-o", "test", model, "tb.sv"], cwd=tmp, check=True, timeout=15
    )
    out = subprocess.run(["vvp", "test"], cwd=tmp, check=True, text=True, stdout=subprocess.PIPE, timeout=15)
    return out.stdout.splitlines()


def check_lowered(case, observed, stage, tmp, counts):
    outputs = ", ".join("dut." + name for name in case.values)
    steps = "\n".join(
        f"p_i=1'b{p}; t_i=1'b{t}; #1 src_clk=1; #1 src_clk=0; #1 dst_clk=1; #1 dst_clk=0; "
        f'$display("%b", {{{outputs}}});'
        for p, t in observed
    )
    bench = f"""
module tb;
    logic src_clk=0, dst_clk=0, p_i, t_i;
    top dut(.src_clk, .dst_clk, .p_i, .t_i);
    initial begin
        {steps}
    end
endmodule
"""
    results = simulate(tmp, f"{stage}.sv", bench)
    for (state, expected), actual in zip(observed.items(), results, strict=True):
        if set(state) <= {"0", "1"}:
            if expected != actual:
                raise ValueError(f"{case.name} {stage} {state}: expected {expected}, got {actual}")
            counts["binary_checks"] += 1
        elif expected != actual:
            # An X/Z condition in procedural if and the synthesized mux can disagree.
            counts[stage + "_xz_differences"] += 1


def endpoints(netlist, dest):
    """Check the launch and capture clocks before cutting fanout pins."""
    mod = netlist["modules"]["top"]

    def bit(name):
        (wire,) = mod["netnames"][name]["bits"]
        return wire

    ffs, drivers = {}, {}
    for name, cell in mod["cells"].items():
        pins = cell["connections"]
        kind = cell["type"]
        if kind in ("$dff", "$sdff", "$_DFF_P_") or kind.startswith("$_SDFF_P"):
            if int(cell["parameters"].get("CLK_POLARITY", "1"), 2) != 1:
                raise ValueError(f"Wrong clock polarity on {name}")
            ffs[tuple(pins["Q"])] = pins
        elif "Y" in pins:
            (out,) = pins["Y"]
            drivers[out] = name
        else:
            raise ValueError(f"Unknown cell {kind}")

    def flop(name, clk):
        pins = ffs[(bit(name),)]
        if pins.get("CLK", pins.get("C")) != [bit(clk)]:
            raise ValueError(f"Unexpected clock for {name}")
        return pins

    launches = {}
    for src in ("p", "t"):
        # opt_clean can remove an unused launch register completely.
        if src in mod["netnames"]:
            if flop(src, "src_clk")["D"] != [bit(src + "_i")]:
                raise ValueError(f"Wrong launch wiring for {src}")
            launches[bit(src)] = src
    return mod, drivers, launches, flop(dest, "dst_clk")


def cone(netlist, dest):
    """Trace one capture, keeping each distinct launch fanout pin."""
    mod, drivers, launches, receiver = endpoints(netlist, dest)
    (root,) = receiver["D"]
    # An optimized FF may implement a mux arm with synchronous reset.
    stack = [(root, False)] + [(v, True) for pin in ("SRST", "R") for v in receiver.get(pin, [])]
    roles = {"p": set(), "t": set()}
    seen, fanout = set(), {}
    while stack:
        wire, control = stack.pop()
        if (wire, control) in seen or wire in ("0", "1"):
            continue
        seen.add((wire, control))
        if wire in launches:
            roles[launches[wire]].add("control" if control else "data")
            continue
        name = drivers[wire]
        for pin, (value,) in mod["cells"][name]["connections"].items():
            if pin == "Y":
                continue
            guard = control or pin == "S"
            stack.append((value, guard))
            if value in launches:
                src = launches[value]
                role = "select" if guard else "data"
                if fanout.get((name, pin), (src, role)) != (src, role):
                    role = "both"
                fanout[name, pin] = (src, role)
    labels = {src: "both" if len(kinds) == 2 else next(iter(kinds), "absent") for src, kinds in roles.items()}
    return labels, root, fanout


def arrival_table(netlist, root, fanout, tmp):
    # Split each immediate fanout pin in a copy of the proc netlist.
    width = len(fanout)
    if not 1 <= width <= 7:
        raise ValueError(f"Unexpected branch count {width}")
    copy_net = copy.deepcopy(netlist)
    mod = copy_net["modules"]["top"]
    buses = [net["bits"] for group in ("netnames", "ports") for net in mod[group].values()]
    buses.extend(bits for cell in mod["cells"].values() for bits in cell["connections"].values())
    last = max(b for bus in buses for b in bus if isinstance(b, int))
    split = list(range(last + 1, last + 1 + width))
    for (name, pin), bit in zip(fanout, split, strict=True):
        mod["cells"][name]["connections"][pin] = [bit]
    for name, direction, bits in (("arrive", "input", split), ("sample", "output", [root])):
        mod["ports"][name] = {"direction": direction, "bits": bits}
        mod["netnames"][name] = {"hide_name": 0, "bits": bits, "attributes": {}}
    (tmp / "split.json").write_text(json.dumps(copy_net))
    log = yosys(
        tmp,
        "read_json split.json; hierarchy -check -top top; check -assert; "
        "eval -table arrive -show sample; write_verilog -noattr split.sv",
    )
    values = {int(key, 2): int(value) for key, value in re.findall(r"\d+'([01]+)\s*\|\s*1'([01])", log)}
    if len(values) != 1 << width:
        raise ValueError("Incomplete or undefined Yosys arrival table")
    bench = f"""
module tb;
    logic [{width - 1}:0] arrive;
    wire sample;
    top dut(.arrive, .sample);
    initial for (int i=0; i<{1 << width}; ++i) begin
        arrive = i; #1; $display("%b", sample);
    end
endmodule
"""
    if simulate(tmp, "split.sv", bench) != [str(values[i]) for i in range(1 << width)]:
        raise ValueError("Icarus and Yosys disagree on branch values")
    return values


def check_orders(item, fanout, values, observed, offset, counts):
    branches = list(fanout)
    pins = {s: [i for i, (src, _) in enumerate(fanout.values()) if src == s] for s in ("p", "t")}
    if not all(pins.values()) or any(role == "both" for _, role in fanout.values()):
        raise ValueError(f"{item.name}: missing or shared branch")
    for (p, t), bits in observed.items():
        if p in "01" and t in "01":
            mask = sum(1 << i for s, val in (("p", p), ("t", t)) if val == "1" for i in pins[s])
            if values[mask] != int(bits[offset]):
                raise ValueError(f"{item.name}: rejoining pins changed D")

    for moving, other in (("p", "t"), ("t", "p")):
        solo = moving == item.removed
        kind = "static" if solo else "dynamic"
        for tied, labels in {**item.conditions, "both": ("none", "none")}.items():
            # Tied pins of one role take a single step. Data and select can
            # still arrive in either order even when both groups are tied.
            masks = {}
            for idx in pins[moving]:
                role = fanout[branches[idx]][1]
                key = role if tied in (role, "both") else idx
                masks[key] = masks.get(key, 0) | (1 << idx)
            found = set()
            for fixed in (0, 1):
                initial = sum(fixed << i for i in pins[other])
                for order in permutations(masks.values()):
                    state = initial
                    path = [values[state]]
                    for group in order:
                        state |= group
                        path.append(values[state])
                    counts[f"{tied}_{kind}_orders"] += 1
                    if sum(a != b for a, b in pairwise(path)) <= 1:
                        continue
                    if (path[0] == path[-1]) != solo:
                        raise ValueError(f"{item.name}: wrong endpoint relation for {moving}")
                    if tied == "free" and fixed not in found:
                        witness = " ".join(".".join(branches[x.bit_length() - 1]) for x in order)
                        print(
                            f"{item.name}.{item.dest} {moving} rises {other}={fixed} "
                            f"D={''.join(map(str, path))} pins {witness}"
                        )
                    found.add(fixed)
                    counts[f"{tied}_{kind}_hits"] += 1
            actual = "both" if len(found) == 2 else str(next(iter(found), "none"))
            expected = labels[0 if solo else 1]
            if expected != actual:
                raise ValueError(f"{item.name}: {moving} rises, {tied=}, expected {expected}, got {actual}")
            if found:
                counts[f"{tied}_{kind}_cases"] += 1


def check(case, captures, mini, tmp, counts):
    observed = replay(case, tmp)
    check_sat(case, observed, tmp)
    check_roles(case, observed, tmp, True)
    nets = lower(case.rtl, tmp, full=True)
    for stage in nets:
        check_lowered(case, observed, stage, tmp, counts)
    if mini:
        start, sep, tail = case.rtl.partition("task automatic mix(input logic r, l);")
        _, end, suffix = tail.partition("endtask")
        if not sep or not end:
            raise ValueError(f"{case.name}: missing task definition")
        reduced = replace(case, rtl=start + sep + "\n        " + mini + "\n    " + end + suffix)
        if replay(reduced, tmp) != observed:
            raise ValueError(f"{case.name}: minimization changed a four-state output")
        check_sat(reduced, observed, tmp)
        nets["minimized"] = lower(reduced.rtl, tmp, full=False)["proc"]
        counts["minimized_cases"] += 1

    for dest, item in captures.items():
        settled = case.roles[dest]
        missing = {s for s, role in item.pins.items() if role != "absent" and settled[s] == "absent"}
        if missing != ({item.removed} if item.removed else set()):
            raise ValueError(f"Wrong shadowed source in {item.name}.{dest}")
        for stage, net in nets.items():
            roles, root, fanout = cone(net, dest)
            active = {s for s, role in roles.items() if role != "absent"}
            expected = item.pins if stage in ("proc", "noopt") else settled
            if stage in ("proc", "noopt", "minimized"):
                match = roles == expected
            else:
                match = active == set(case.sources[dest])
            if not match:
                raise ValueError(f"{item.name}.{dest} {stage}: expected {expected}, got {roles}")
            counts[stage] += len(active)
            if item.removed and stage == "proc":
                counts["shadowed"] += 1
                values = arrival_table(net, root, fanout, tmp)
                counts["vectors"] += len(values)
                check_orders(item, fanout, values, observed, list(case.values).index(dest), counts)


if __name__ == "__main__":
    variants = {}
    with (HERE / "minimized.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            if row["name"] in variants or not row["body"] or None in row:
                raise ValueError(f"Invalid minimized case: {row}")
            variants[row["name"]] = row["body"]
    totals = Counter()
    with tempfile.TemporaryDirectory() as work:
        for example, receivers in cases():
            check(example, receivers, variants.pop(example.name, None), Path(work), totals)
            totals["cases"] += 1
            totals["pairs"] += 2 * len(receivers)
    if variants:
        raise ValueError(f"Unknown minimization cases: {list(variants)}")
    print("Tied pins   Hazard    Cases  Orders with extra edges")
    for mode in ("free", "select", "data", "both"):
        for kind in ("static", "dynamic"):
            key = f"{mode}_{kind}_"
            cases_hit = totals[key + "cases"]
            hits, orders = totals[key + "hits"], totals[key + "orders"]
            print(f"{mode:<11} {kind:<9} {cases_hit:>5}  {hits}/{orders}")
    print({k: v for k, v in totals.items() if "_static_" not in k and "_dynamic_" not in k})
