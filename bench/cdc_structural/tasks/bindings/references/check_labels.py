"""Compare original by-reference task calls with independent inline receivers."""

import argparse
import subprocess
import sys
import tempfile
from collections import Counter
from itertools import chain
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[4]))
from bench.cdc_structural.tasks.bindings.actuals.check_labels import fixtures, verify
from bench.cdc_structural.tasks.bindings.references.designs import (
    contexts,
    designs,
    live,
    samples,
)
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import check_lowered


def cases(inline=False):
    yield from fixtures(HERE / "labels.csv", dict(samples(designs(), inline=inline)))


def controls(inline=False):
    yield from fixtures(HERE / "controls.csv", dict(samples(live(), shared=True, inline=inline)))


def scope_controls(inline=False):
    yield from fixtures(HERE / "contexts.csv", dict(samples(contexts(), shared=True, inline=inline)))


def compare_slang(tmp, tables):
    # Native lowering is a comparison target. Never derive labels from it.
    counts = Counter()
    for case in chain(cases(), controls(), scope_controls()):
        (tmp / "original.sv").write_text(case.rtl)
        script = "read_slang --top top original.sv; proc; opt; check -assert; write_verilog -noattr native.sv"
        proc = subprocess.run(
            ["yosys", "-q", "-m", "slang", "-p", script],
            cwd=tmp, text=True, capture_output=True, timeout=30, check=False,
        )
        if proc.returncode:
            print(case.name, "lowering failed", proc.stderr.strip()[:200])
            counts["failed"] += 1
            continue
        try:
            check_lowered(case, tables[case.name], "native", tmp, Counter())
        except ValueError as error:
            counts["different"] += 1
            print(error)
        else:
            counts["matched"] += 1
    print("Yosys read_slang binary captures by circuit", dict(counts))


def check_originals(tmp, tables):
    # Compile the unmodified task syntax into one simulation. Exercise
    # successive launches so a stale alias cannot pass just on reset.
    sources, instances, prints = [], [], []
    for case in chain(cases(), controls(), scope_controls()):
        unit = "case_" + case.name
        sources.append(case.rtl.replace("module top(", f"module {unit}("))
        instances.append(f"{unit} dut_{unit}(.src_clk, .dst_clk, .p_i, .t_i, .q(), .snapshot());")
        prints.append(f'$display("sample {case.name} %b%b %b%b", p_i, t_i, dut_{unit}.q, dut_{unit}.snapshot);')
    sources.append(f"""
module tb;
    logic p_i, t_i, src_clk=0, dst_clk=0;
    {" ".join(instances)}
    initial begin
        for (int seq=0; seq<16; ++seq)
        for (int edge_idx=0; edge_idx<2; ++edge_idx) begin
            {{p_i, t_i}} = seq[edge_idx*2 +: 2];
            #1 src_clk=1; #1 src_clk=0;
            #1 dst_clk=1; #1 dst_clk=0;
            {" ".join(prints)}
        end
        $finish;
    end
endmodule
""")
    (tmp / "originals.sv").write_text("\n".join(sources))
    # Verilator may treat a writable ref as another driver even when the
    # task only reads it. Keep the warning visible and verify every capture.
    subprocess.run(
        ["verilator", "--binary", "--timing", "--top-module", "tb", "--quiet", "-Wno-fatal", "originals.sv"],
        cwd=tmp, timeout=180, check=True, stdout=subprocess.DEVNULL,
    )
    lines = subprocess.check_output([tmp / "obj_dir/Vtb"], cwd=tmp, text=True, timeout=20).splitlines()
    observed = {name: [] for name in tables}
    for line in lines:
        if line.startswith("sample "):
            _, name, launch, capture = line.split()
            observed[name].append((launch, capture))
    for name, table in tables.items():
        expected = []
        for seq in range(16):
            for step in (0, 2):
                state = f"{(seq >> step) & 3:02b}"
                expected.append((state, table[state]))
        if observed[name] != expected:
            raise ValueError(f"{name}: expected {expected[:8]}, received {observed[name][:8]}")
    print("Verilator original RTL captures", sum(map(len, observed.values())))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sat", action="store_true", help="also prove binary outputs and trace inline netlist pins")
    parser.add_argument("--compare-slang", action="store_true", help="compare Yosys read_slang on the original tasks")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        results = verify("Inline", cases(True), {}, root, args.sat)
        results.update(verify("Inline controls", controls(True), {}, root, args.sat))
        results.update(verify("Scope controls", scope_controls(True), {}, root, args.sat))
        check_originals(root, results)
        if args.compare_slang:
            compare_slang(root, results)
