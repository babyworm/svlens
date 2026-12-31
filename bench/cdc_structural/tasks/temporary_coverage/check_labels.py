"""Prove next-state equations and compare history-dependent RTL captures."""

import argparse
import csv
import json
import sys
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import BINARY, run
from bench.cdc_structural.tasks.temporary_coverage.designs import cases

LABELS = Path(__file__).with_name("labels.csv")
STAGES = ("proc", "opt", "synth")
RTL = tuple(map("".join, product("01xz", repeat=4)))
HISTORIES = tuple(map("".join, product("01", repeat=4)))


def stimulus(count, stem):
    return f"""module tb;
    logic src_clk, dst_clk, p_i, t_i, u_i;
    wire p, t, u, q, snapshot;
    logic [3:0] vectors [0:{count-1}];
    top dut(.*);
    task automatic launch(input logic [2:0] bits);
        {{p_i,t_i,u_i}} = bits;
        #1 src_clk=1; #1 src_clk=0;
    endtask
    task automatic capture();
        #1 dst_clk=1; #1 dst_clk=0;
    endtask
    initial begin
        src_clk=0; dst_clk=0;
        $readmemb("{stem}.mem", vectors);
        for (integer i=0; i<{count}; ++i) begin
            launch(3'b000); capture();
            launch({{vectors[i][3], 2'b00}}); capture();
            launch(vectors[i][2:0]);
            if ({{p,t,u,q,snapshot}} !== {{vectors[i][2:0],2'b00}}) $fatal(1, "history did not converge");
            capture();
            $display("%b %b", vectors[i], {{q,snapshot}});
        end
    end
endmodule
"""


def simulate(cwd, case, design, vectors):
    stem = "rtl" if design == "top" else "binary"
    run(cwd, "iverilog", "-g2012", "-s", "tb", "-o", "sim", f"{design}.sv", f"{stem}_tb.sv")
    trace = run(cwd, "vvp", "sim")
    (cwd / "sim").unlink()
    (cwd / f"{design}.txt").write_text(trace)
    rows = [line.split() for line in trace.splitlines()]
    if tuple(v for v, _ in rows) != vectors:
        raise ValueError(f"{case.name} {design}: incomplete history")
    for vector, value in rows:
        if value != case.expected(*vector):
            raise ValueError(f"{case.name} {design}: {vector} gave {value}, expected {case.expected(*vector)}")
    table = dict(rows)
    changed = [v for v in BINARY if table["0" + v] != table["1" + v]]
    if bool(changed) != bool(case.required):
        raise ValueError(f"{case.name} {design}: history sensitivity disagrees with CSV")
    return changed


def proofs(case):
    # A complete write must hold for arbitrary prior state. Otherwise cover
    # every a value, including all combinations of the irrelevant lower bits.
    initial = range(1 << case.width) if case.required else (None,)
    for old in initial:
        history = str(old >> (case.width - 1)) if old is not None else "0"
        prior = "" if old is None else f" -set-init a {old}"
        for p, t, u in BINARY:
            q, snap = case.expected(history, p, t, u)
            # After the exchange a takes the pre-exchange b, whose high
            # bit is always p. The initial b and all other FFs stay free.
            next_a = int(p + u if case.width == 2 else p + t + u, 2)
            yield (
                f"sat -seq 2 -set-init p {p} -set-init t {t} -set-init u {u}{prior} "
                f"-prove q {q} -prove snapshot {snap} -prove a {next_a} -prove-skip 1 -verify"
            )


def inventory(path, case):
    top = json.loads(path.read_text())["modules"]["top"]
    pins = {s: wire["bits"][0] for s, wire in top["ports"].items()}
    clocks = {}
    drivers = {}
    for cell in top["cells"].values():
        wires = cell["connections"]
        if "Q" not in wires:
            continue
        if "dff" not in cell["type"].lower() or int(cell["parameters"].get("CLK_POLARITY", "1"), 2) != 1:
            raise ValueError(f"{path}: unexpected storage {cell['type']}")
        for bit, data in zip(wires["Q"], wires["D"], strict=True):
            clocks[bit] = wires.get("CLK", wires.get("C"))
            drivers[bit] = data
    visible = {pins[s] for s in ("p", "t", "u", "q", "snapshot")}
    if len(visible) != 5:
        raise ValueError(f"{path}: merged outputs")
    for signal in ("p", "t", "u", "q", "snapshot"):
        clock = "src_clk" if signal in ("p", "t", "u") else "dst_clk"
        if clocks.get(pins[signal]) != [pins[clock]]:
            raise ValueError(f"{path}: missing FF or wrong clock on {signal}")
    if case.drivers and path.stem.endswith(("_opt", "_proc")):
        word = top["netnames"]["a"]["bits"]
        if (any(clocks.get(bit) != [pins["dst_clk"]] for bit in word)
                or [drivers[bit] for bit in word] != [pins[src] for src in case.drivers]):
            raise ValueError(f"{path}: unexpected final D inputs on a")
    extra = clocks.keys() - visible
    names = []
    for word in case.words:
        wire = top["netnames"].get(word, {})
        bits = wire.get("bits", [])
        for lane, bit in enumerate(bits):
            if bit in extra:
                index = len(bits) - 1 - lane if wire.get("upto") else lane
                names.append(f"{word}[{index}]")
    return {"ff_bits": len(clocks), "extra_bits": len(extra), "word_bits": names}


def synthesize(cwd, case, reader):
    slang = reader == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    checks = list(proofs(case))
    script = [
        f"{read} top.sv", "hierarchy -top top", "proc", "check -assert", f"write_json {reader}_proc.json",
        *checks,
        "opt", "check -assert", f"write_json {reader}_opt.json",
        "synth -top top", "check -assert", f"write_json {reader}_synth.json", f"write_verilog -noattr {reader}.sv",
    ]
    (cwd / f"{reader}.ys").write_text("\n".join(script) + "\n")
    plugin = ("-m", "slang") if slang else ()
    log = run(cwd, "yosys", "-Q", "-T", *plugin, f"{reader}.ys")
    (cwd / f"{reader}.log").write_text(log)
    if log.count("SAT proof finished - no model found: SUCCESS!") != len(checks):
        raise ValueError(f"{case.name}: incomplete SAT run")
    counts = {stage: inventory(cwd / f"{reader}_{stage}.json", case) for stage in STAGES}
    final = counts["synth"]
    if final["extra_bits"] != len(case.required) or final["word_bits"] != ([case.held_bit] if case.held_bit else []):
        raise ValueError(f"{case.name} {reader}: unexpected final FFs {final}")
    return counts


def verify(out):
    suite = list(cases())
    with LABELS.open(newline="") as stream:
        rows = [["case", "cause", "word", "held_bit"], *[list(row) for case in suite for row in case.labels]]
        if list(csv.reader(stream)) != rows:
            raise ValueError("labels.csv and word labels disagree")
    counts, details = Counter(), {}
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        for stem, vectors in (("rtl", RTL), ("binary", HISTORIES)):
            (cwd / f"{stem}.mem").write_text("\n".join(vectors) + "\n")
            (cwd / f"{stem}_tb.sv").write_text(stimulus(len(vectors), stem))
        changed = simulate(cwd, case, "top", RTL)
        counts.update(designs=1, rtl=len(RTL), changed_pairs=len(changed))
        record = {"cause": case.cause, "held_bit": case.held_bit, "sensitive_launches": changed}
        for reader in ("native", "slang"):
            record[reader] = synthesize(cwd, case, reader)
            simulate(cwd, case, reader, HISTORIES)
            counts[reader + "_proofs"] += len(list(proofs(case)))
            counts[reader + "_replays"] += len(HISTORIES)
        details[case.name] = record
    (out / "inventory.json").write_text(json.dumps(details, indent=2) + "\n")
    return dict(counts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, replay traces, proof logs and FF inventories")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
