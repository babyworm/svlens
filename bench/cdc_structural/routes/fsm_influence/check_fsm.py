"""Compare the physical cone and binary influence of SPI-style transition events."""

import argparse
import csv
import json
import shutil
import subprocess
import sys
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
SOURCES = ("state_q", "lead_q", "trail_q", "enable_q", "override_q", "stall_q")
CLOCKS = {"sync": (), "lead": ("lead_q",), "trail": ("trail_q",), "both": ("lead_q", "trail_q")}
ROLES = {"absent": (False, False), "inert": (True, False), "live": (True, True)}
ELABORATE = "read_verilog -sv top.sv; hierarchy -top top; proc; check -assert; "


def variants():
    rtl = (HERE / "fsm.sv").read_text()
    target = "(state_d == WaitLead)"
    high = rtl.replace(target, "(state_d == High)")
    idle = rtl.replace(target, "(state_d == Idle)")
    guard = rtl.replace("if (override_q)", "if (override_q && lead_q == 0)")
    return {
        "start": rtl,
        "high": high,
        "idle": idle,
        "either": rtl.replace(target, "(state_d == High || state_d == Idle)"),
        "level": rtl.replace("changed && ", ""),
        "priority": idle.replace("!override_q &&", "override_q &&"),
        "retarget": rtl.replace("if (trail_q == 0) state_d = Idle;", "if (trail_q == 0) state_d = WaitLead;"),
        "default_lead": rtl.replace("state_d = state_q;", "state_d = WaitLead;"),
        "omit_lead": high.replace("if (lead_q == 0) ", ""),
        "omit_trail": idle.replace("if (trail_q == 0) ", ""),
        "guarded": guard,
        "released": guard.replace("!override_q && ", ""),
    }


def cases():
    """Yield name, RTL, and source -> (launch clock, structural path, binary influence) at event_q."""
    designs = variants()
    with (HERE / "labels.csv").open() as stream:
        labels = list(csv.DictReader(stream))
    if [row["name"] for row in labels] != list(designs):
        raise ValueError("Missing or duplicate FSM label")
    for row in labels:
        for placement, asynchronous in CLOCKS.items():
            rtl = designs[row["name"]]
            expected = {}
            for source in SOURCES:
                clock = "src_clk" if source in asynchronous else "dst_clk"
                rtl = rtl.replace(f"dst_clk) {source} <=", f"{clock}) {source} <=")
                expected[source] = clock, *ROLES[row[source]]
            yield row["name"] + "_" + placement, rtl, expected


def lower(rtl):
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        table = " ".join("-table " + name for name in SOURCES)
        script = ELABORATE + f"write_json pins.json; eval {table} -show event_d"
        run = subprocess.run(["yosys", "-Q", "-T", "-p", script], cwd=tmp, timeout=30, text=True,
                             stdout=subprocess.PIPE, check=True)
        module = json.loads(Path(tmp, "pins.json").read_bytes())["modules"]["top"]
    header = [*reversed(SOURCES), "|", "event_d"]
    states = {}
    found_header = False
    for line in run.stdout.splitlines():
        if "|" not in line:
            continue
        fields = line.replace("\\", "").split()
        if fields == header:
            found_header = True
            continue
        if set(line.strip()) <= set("-| "):
            continue
        if not found_header or len(fields) != len(header) or fields[-2] != "|":
            raise ValueError(f"Malformed Yosys table row {line}")
        state = tuple(int(v.split("'")[1], 2) for v in reversed(fields[:-2]))
        if state in states or fields[-1] not in ("1'0", "1'1"):
            raise ValueError(f"Duplicate state or undefined comparison {line}")
        states[state] = fields[-1] == "1'1"
    if states.keys() != set(product(range(4), range(4), range(4), range(2), range(2), range(2))):
        raise ValueError("Incomplete 512-row truth table")
    return module, states


def classify(rtl):
    module, states = lower(rtl)

    def bits(name):
        return module["netnames"][name]["bits"]

    ffs, gates = {}, {}
    for cell in module["cells"].values():
        pins = cell["connections"]
        if cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2):
            ffs[tuple(pins["Q"])] = pins
        elif cell["type"] in {"$mux", "$pmux", "$eq", "$ne", "$logic_not", "$logic_and", "$logic_or"}:
            upstream = {b for key, group in pins.items() if key != "Y" for b in group}
            for bit in pins["Y"]:
                gates[bit] = upstream
        else:
            raise ValueError(f"Unexpected cell {cell['type']}")
    capture = ffs[tuple(bits("event_q"))]
    if capture["CLK"] != bits("dst_clk") or capture["D"] != bits("event_d") or len(ffs) != 7:
        raise ValueError("Unexpected FF inventory or receiver D")
    reached = set()
    pending = set(capture["D"])
    while pending:
        bit = pending.pop()
        reached.add(bit)
        pending.update(gates.get(bit, set()) - reached)
    result = {}
    for i, name in enumerate(SOURCES):
        q = bits(name)
        launch = ffs[tuple(q)]
        if launch["D"] != bits(name[:-1] + "i"):
            raise ValueError(f"Unexpected launch wiring for {name}")
        clock, = (clk for clk in ("src_clk", "dst_clk") if bits(clk) == launch["CLK"])
        # Vary one register at a time and hold all other snapshots fixed.
        active = any(val != states[state[:i] + (0,) + state[i + 1:]] for state, val in states.items())
        result[name] = clock, bool(reached.intersection(q)), active
    return result


def check_arrivals(rtl, mixed):
    # Lead expires. Let the change detector see the new state while the
    # event decoder still sees the old one, then check the opposite order.
    probe = ("eval -set state_q 1 -set enable_q 1 -set trail_q 1 -set stall_q 0 "
             "-set override_q 0 -show state_d -show changed -show event_d -set lead_q ")
    script = ELABORATE + "; ".join(probe + v for v in ("1", "0", "1 -set changed 1", "0 -set changed 0"))
    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        run = subprocess.run(["yosys", "-Q", "-T", "-p", script], cwd=tmp, timeout=30, text=True,
                             stdout=subprocess.PIPE, check=True)
    expected = [(1, 0, 0), (2, 1, 0), (1, 1, mixed), (2, 0, 0)]
    values = [int(line.split("'")[-1].strip("."), 2) for line in run.stdout.splitlines()
              if line.startswith("Eval result:")]
    if values != [v for row in expected for v in row]:
        raise ValueError(f"Unexpected result for split event paths {values}")


def observe(binary, rtl, labels):
    if not __package__ and str(HERE.parents[3]) not in sys.path:
        sys.path.insert(0, str(HERE.parents[3]))
    from bench.cdc_structural.repeat.compare import columns

    with TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        run = subprocess.run([binary, "cdc", "--top", "top", "top.sv", "--strict", "--format", "all",
                              "-q", "-o", "."], cwd=tmp, check=False, capture_output=True, text=True, timeout=30)
        if run.returncode not in range(255):
            raise RuntimeError(run.stderr)
        crossings = json.loads(Path(tmp, "cdc_report.json").read_bytes())["crossings"]
        net = dict(columns(Path(tmp, "cdc_report.html")))
    nodes = [node["name"].removeprefix("top.") for node in net["nodes"]]
    clocks = {n: clock for n, (clock, _, _) in labels.items()} | {"event_q": "dst_clk"}
    if len(nodes) != len(clocks) or set(nodes) != set(clocks):
        raise ValueError("Unexpected svlens FF inventory")
    if any("top." + clocks[n] != node["clock"] for n, node in zip(nodes, net["nodes"], strict=True)):
        raise ValueError("Unexpected svlens clocks")
    edges = set()
    for i, j, *_ in net["edges"]:
        if nodes[j] != "event_q" or nodes[i] not in labels or nodes[i] in edges:
            raise ValueError("Unexpected or duplicate svlens FF edge")
        edges.add(nodes[i])
    alerts = Counter((r["source"].removeprefix("top."), r["rule"], r["category"])
                     for r in crossings if r["dest"] == "top.event_q")
    return edges, alerts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--svlens", help="Also measure the FF graph and structural CDC alerts")
    args = parser.parse_args()
    binary = shutil.which(args.svlens) if args.svlens else None
    if args.svlens and not binary:
        raise FileNotFoundError(args.svlens)
    counts, edges, alerts = Counter(), Counter(), Counter()
    for name, rtl, labels in cases():
        actual = classify(rtl)
        if actual != labels:
            raise ValueError(f"{name} expected {labels}, got {actual}")
        if name in ("start_lead", "priority_lead"):
            check_arrivals(rtl, int(name == "start_lead"))
        keys = {src: clk + "/" + next(k for k, v in ROLES.items() if v == (path, active))
                for src, (clk, path, active) in labels.items()}
        counts.update(keys.values())
        if binary:
            seen, findings = observe(Path(binary).absolute(), rtl, labels)
            edges.update(keys[src] for src in seen)
            for (src, rule, category), n in findings.items():
                alerts[f"{keys[src]}/{rule}/{category}"] += n
    summary = {"verified_pairs": counts}
    if binary:
        summary.update(edges=edges, alerts=alerts)
    print(json.dumps(summary, sort_keys=True))


if __name__ == "__main__":
    main()
