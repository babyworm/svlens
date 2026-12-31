# SPDX-License-Identifier: MIT
"""Verify divider cycle labels independently using Icarus, Yosys and ABC PDR."""

import argparse
import csv
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent


def repeat(row):
    """Return the first full driver state seen twice and the intervening period."""
    if len(row["phase"]) != 10 or len(row["div"]) != 10:
        raise ValueError(f"Missing driver samples in {row['case']}")
    seen = {}
    for p, state in enumerate(zip(row["phase"], row["div"], strict=True)):
        if state in seen:
            return seen[state], p - seen[state]
        seen[state] = p
    raise ValueError(f"No repeat in {row['case']}")


def events(row, key):
    if row[key] == "-":
        return []
    return list(map(int, row[key].split("|")))


def cases():
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    if {r["case"] for r in rows} != {"cycle", "prefix", "late", "once", "reassert"} or len(rows) != 5:
        raise ValueError("Missing or duplicated cycle case")
    for row in rows:
        start, period = int(row["repeat_from"]), int(row["period"])
        if row["define"] != row["case"].upper() or repeat(row) != (start, period):
            raise ValueError(f"Invalid cycle in {row['case']}")
    return rows


def samples(row):
    rises, loads = events(row, "rises"), events(row, "loads")
    if rises != [p for p in range(1, 10) if p in rises] or loads != [p for p in rises if p in loads]:
        raise ValueError(f"Invalid edge or load in {row['case']}")
    count = first = second = 0
    for p, (phase, div) in enumerate(zip(row["phase"], row["div"], strict=True)):
        payload = 0 if p == 0 else 1 if p <= 3 else 3
        if p in rises:
            count += 1
            second = first
        if p in loads:
            first = payload
        yield p, int(phase), int(div), count, payload, first, second


def run(work, cmd, log):
    with (work / log).open("w") as f:
        p = subprocess.run(cmd, cwd=work, stdout=f, stderr=subprocess.STDOUT, timeout=90, check=False)
    if p.returncode:
        raise ValueError(f"Command failed. See {work / log}")
    return (work / log).read_text()


def simulate(work, row):
    run(work, ["iverilog", "-g2012", "-s", "replay", "-o", "sim", "-D" + row["define"],
               HERE / "cycle.sv", HERE / "replay.sv"], "compile.log")
    log = run(work, ["vvp", "sim"], "rtl.log")
    actual = [tuple(map(int, line.split()[1:])) for line in log.splitlines() if line.startswith("P ")]
    if actual != list(samples(row)):
        raise ValueError(f"Unexpected RTL events. See {work / 'rtl.log'}")


def monitor(row):
    """Compare the repeating trace to the RTL for every parent edge after reset."""
    start, period = repeat(row)
    last = start + period - 1
    checks = "\n".join(f"        {i}: assert (phase == {row['phase'][i]} && div == {row['div'][i]});"
                       for i in range(last + 1))
    loads = events(row, "loads")
    guard = f"if (parent_count < {loads[0]}) " if loads else ""
    return f"""
logic [1:0] boot = 0;
always @($global_clock) if (boot < 3) boot <= boot + 1;
(* keep *) logic [3:0] parent_count = 0;
always @(posedge p) if (parent_count < 10) parent_count <= parent_count + 1;

always @* begin
    assume (rst_n == (boot >= 2));
    if (boot < 3) assume (!s && !p);
end

`ifdef PROVE
logic [3:0] slot = 0;
always @(posedge p) slot <= slot == {last} ? {start} : slot + 1;
always @* if (boot == 3) begin
    case (slot)
{checks}
        default: assert (0);
    endcase
    {guard}assert (stage1 == 0 && stage2 == 0);
end
`endif
"""


def formal(work, row):
    rtl = (HERE / "cycle.sv").read_text().replace("endmodule", monitor(row) + "endmodule")
    (work / "formal.sv").write_text(rtl)
    read = f"read_verilog -formal -sv -D{row['define']}"
    first, second = list(samples(row))[-1][-2:]
    (work / "cover.ys").write_text(f"""{read} formal.sv
prep -top cycle_driver
clk2fflogic
opt -full
check -assert
sat -seq 26 -set-init-def -set-def-inputs -set-assumes -set-at 26 parent_count 9 -set-at 26 payload 3 -set-at 26 stage1 {first} -set-at 26 stage2 {second} -show p,s,parent_count,phase,div,payload,stage1,stage2 -dump_vcd cover.vcd
""")
    log = run(work, ["yosys", "-Q", "-s", "cover.ys"], "cover.log")
    if "SAT solving finished - model found:" not in log or not (work / "cover.vcd").stat().st_size:
        raise ValueError(f"Missing P9 cover in {work}")
    (work / "safety.sby").write_text(f"""[options]
mode prove
multiclock on
timeout 60
[engines]
abc pdr
[script]
{read} -DPROVE formal.sv
prep -top cycle_driver
[files]
formal.sv
""")
    if "DONE (PASS, rc=0)" not in run(work, ["sby", "-f", "safety.sby"], "proof.log"):
        raise ValueError(f"No PDR proof in {work}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    for row in cases():
        work = args.output / row["case"]
        work.mkdir(parents=True, exist_ok=True)
        simulate(work, row)
        # A settled step model can hide a pulse from reset reassertion.
        if row["case"] != "reassert":
            formal(work, row)
    print("Verified 5 RTL schedules, 4 SAT covers and 4 PDR proofs.")


if __name__ == "__main__":
    main()
