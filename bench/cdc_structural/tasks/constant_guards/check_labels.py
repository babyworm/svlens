"""Verify the hand-written four-state table and the binary-only FF path."""

import argparse
import csv
import json
import sys
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import run
from bench.cdc_structural.tasks.constant_guards.designs import cases

PAIRS = ("00", "01", "10", "11")


def live(table):
    """A fixed opposite input must witness the effect of toggling this input."""
    d00, d01, d10, d11 = table
    return d00 != d10 or d01 != d11, d00 != d01 or d10 != d11


def labels(suite):
    suite = list(suite)
    with Path(__file__).with_name("labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    tables = {case: {} for case in suite}
    keys = [(case, dest) for case in suite for dest in case.outputs]
    for (case, dest), row in zip(keys, rows, strict=True):
        if (row["form"], row["c"], row["output"]) != (case.form, case.state, dest):
            raise ValueError(f"{case.name}: expected a row for {dest}")
        table = "".join(row["d" + pair] for pair in PAIRS)
        if tuple(map(int, live(table))) != (int(row["src_live"]), int(row["here_live"])):
            raise ValueError(f"{case.name}: wrong influence labels for {dest}")
        tables[case][dest] = table
    return tables


def replay(work, case, tables):
    # Change both primary data inputs before the sample so a bypass of
    # either launch register cannot mimic the intended capture.
    tb = f"""module tb;
    logic src_clk = 0, dst_clk = 0, src_i, here_i;
    wire {", ".join(case.outputs)};
    top dut(.*);
    initial begin
        for (integer i = 0; i < 4; i++) begin
            {{src_i, here_i}} = i[1:0];
            #1 src_clk = 1; #1 src_clk = 0;
            #1 dst_clk = 1; #1 dst_clk = 0;
            {{src_i, here_i}} = ~i[1:0];
            $write("%b%b ", dut.src, dut.here);
            #1 dst_clk = 1; #1 dst_clk = 0;
            $display("%b", {{{", ".join(case.outputs)}}});
        end
    end
endmodule
"""
    (work / "tb.sv").write_text(tb)
    run(work, "iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv", "tb.sv")
    log = run(work, "vvp", "sim")
    (work / "sim").unlink()
    (work / "trace.txt").write_text(log)
    for index, (pair, row) in enumerate(zip(PAIRS, log.splitlines(), strict=True)):
        expected = pair + " " + "".join(tables[dest][index] for dest in case.outputs)
        if row != expected:
            raise ValueError(f"{case.name}: wrong sample {row}, expected {expected}")


def check_pins(path, case, tables):
    mod = json.loads(path.read_text())["modules"]["top"]
    bits = {name: wire["bits"] for name, wire in mod["netnames"].items()}
    ffs = {cell["connections"]["Q"][0]: cell for cell in mod["cells"].values() if cell["type"] == "$dff"}

    def check(signal, clock, driver):
        ff = ffs[bits[signal][0]]
        pins = ff["connections"]
        if pins["CLK"] != bits[clock] or int(ff["parameters"]["CLK_POLARITY"], 2) != 1:
            raise ValueError(f"{case.name}: wrong clock on {signal}")
        if pins["D"] != bits[driver]:
            raise ValueError(f"{case.name}: wrong D pin on {signal}, expected {driver}")

    check("src", "src_clk", "src_i")
    check("here", "dst_clk", "here_i")
    for dest, table in tables.items():
        check(dest, "dst_clk", {"0011": "src", "0101": "here"}[table])


def synthesize(work, case, tables, frontend):
    if case.state not in ("0", "1"):
        raise ValueError("Synthesis requires a binary guard")
    slang = frontend == "slang"
    read = "read_slang --top top" if slang else "read_verilog -sv"
    script = f"{read} top.sv; hierarchy -top top; proc; opt_expr; check -assert; write_json {frontend}.json"
    run(work, "yosys", "-Q", "-T", *(["-m", "slang"] if slang else []), "-p", script)
    netlist = work / f"{frontend}.json"
    check_pins(netlist, case, tables)
    proofs = [f"read_json {netlist.name}"]
    for index, (src, here) in enumerate(PAIRS):
        goals = " ".join(f"-prove {dest} {table[index]}" for dest, table in tables.items())
        proofs.append(f"sat -seq 2 -set-init src {src} -set-init here {here} -prove-skip 1 {goals} -verify")
    (work / f"{frontend}.ys").write_text("\n".join(proofs) + "\n")
    log = run(work, "yosys", "-Q", "-T", f"{frontend}.ys")
    (work / f"{frontend}.log").write_text(log)
    if log.count("SAT proof finished - no model found: SUCCESS!") != len(PAIRS):
        raise ValueError(f"{case.name}: incomplete proofs")


def verify(out):
    counts = Counter()
    for case, tables in labels(cases()).items():
        work = out / case.name
        work.mkdir(parents=True, exist_ok=True)
        (work / "top.sv").write_text(case.rtl)
        replay(work, case, tables)
        counts["circuits"] += 1
        counts["outputs"] += len(tables)
        counts["rtl_vectors"] += len(PAIRS)
        if case.state in ("0", "1"):
            for frontend in ("native", "slang"):
                synthesize(work, case, tables, frontend)
                counts["netlists"] += 1
                counts["output_d_pins"] += len(tables)
                counts["sat"] += len(PAIRS)
    return dict(counts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Store each module, replay and binary proof")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
