# SPDX-License-Identifier: MIT
"""Verify and score divider replay across shared and independent clock roots."""

import argparse
import csv
import itertools
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent


def cases():
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    keys = {(r["divider"], r["gates"], r["domain"]) for r in rows}
    expected = set(itertools.product(("source", "destination"), "012", ("shared", "independent")))
    if keys != expected or len(rows) != len(keys):
        raise ValueError("Missing or duplicate case")
    return rows


def starts(row):
    if row["domain"] == "shared":
        return 13, 13
    return (46, 10) if row["divider"] == "source" else (10, 34)


def sgdc(row):
    domain = "A" if row["domain"] == "shared" else "B"
    return f"""current_design phase_case
clock -name s -domain A -period 10 -edge {{0 5}}
clock -name p -domain {domain} -period 10 -edge {{0 5}}
reset -name rst_n -value 0 -async
set_case_analysis -name go -value 1
set_case_analysis -name pass -value 1
"""


def run(work, cmd, log, tool=False):
    with (work / log).open("w") as f:
        p = subprocess.run(cmd, cwd=work, timeout=90, stdout=f, stderr=subprocess.STDOUT, check=False)
    if p.returncode != 0 and not (tool and 0 < p.returncode <= 254):
        raise ValueError(f"Command failed. See {work / log}")
    return (work / log).read_text()


def oracle(work, row, macros):
    shared = row["domain"] == "shared"
    for order in ("pre", "settled"):
        wd = work / order
        wd.mkdir(exist_ok=True)
        flags = ["ORACLE", *macros]
        if shared:
            flags.append("SHARED")
        if order == "settled":
            flags.append("SETTLED")
        defines = " ".join("-D" + s for s in flags)
        # Cover an actual load and a changed source in the same history.
        # The endpoint constraints below are absent from the safety proof.
        (wd / "cover.vcd").unlink(missing_ok=True)
        (wd / "cover.ys").write_text(f"""read_verilog -formal -sv {defines} ../phase.sv
prep -top phase_case
clk2fflogic
opt -full
check -assert
sat -seq 14 -set-init-def -set-def-inputs -set-assumes -set-at 14 done 1 -set-at 14 payload 3 -set-at 14 stage1 {row["sample"]} -show p,s,rst_n,go,pass,data,div,payload,done,stage1 -dump_vcd cover.vcd
""")
        log = run(wd, ["yosys", "-Q", "-s", "cover.ys"], "cover.log")
        if "SAT solving finished - model found:" not in log or not (wd / "cover.vcd").stat().st_size:
            raise ValueError(f"Missing cover for {wd}")
        if shared:
            (wd / "safety.sby").write_text(f"""[options]
mode prove
multiclock on
timeout 60
[engines]
abc pdr
[script]
read_verilog -formal -sv -DPROVE {defines} phase.sv
prep -top phase_case
[files]
../phase.sv
""")
            log = run(wd, ["sby", "-f", "safety.sby"], "proof.log")
            if "DONE (PASS, rc=0)" not in log:
                raise ValueError(f"No safety proof in {wd}")

    run(work, ["iverilog", "-g2012", "-s", "replay", "-o", "sim", *("-D" + s for s in macros),
               "phase.sv", str(HERE / "replay.sv")], "compile.log")
    s, p = starts(row)
    (work / "rtl.vcd").unlink(missing_ok=True)
    log = run(work, ["vvp", "sim", f"+S={s}", f"+P={p}"], "vvp.log")
    if not (work / "rtl.vcd").stat().st_size:
        raise ValueError(f"Missing RTL waveform in {work}")
    for key, expected in (("change", f"{row['change_ns']} 3"), ("capture", f"{row['capture_ns']} {row['sample']}"),
                          ("final", f"1 3 {row['sample']}")):
        if [line for line in log.splitlines() if line.startswith(key + " ")] != [key + " " + expected]:
            raise ValueError(f"Unexpected {key} in {work}")


def evaluate(binary, work, macros):
    report = work / "cdc_report.json"
    report.unlink(missing_ok=True)
    for old in (work / "waves").glob("hold-*.vcd"):
        old.unlink()
    options = [item for name in macros for item in ("-D", name)]
    run(work, [str(binary), "cdc", "--top", "phase_case", "phase.sv", *options, "--sgdc",
               "mode.sgdc", "--data-hold-vcd", "waves", "--format", "json", "-q", "-o", "."],
        "tool.log", tool=True)
    rows = [r for r in json.loads(report.read_bytes())["crossings"]
            if r["source"] == "phase_case.payload" and r["dest"] == "phase_case.stage1"]
    if not rows:
        return "missing", ""
    row, = rows
    h = row.get("hold_check", {})
    status = h.get("status", "not_checked")
    if status == "violated" and (not h.get("trace") or not (work / h.get("vcd", "")).is_file()):
        raise ValueError(f"No witness in {work}")
    if status == "unproven" and (h.get("trace") or h.get("vcd")):
        raise ValueError(f"Unexpected witness in {work}")
    return status, h.get("clock_replay", {}).get("kind", "")


def counts(rows):
    def count(status, domain=None):
        return sum(r["status"] == status and domain in (None, r["domain"]) for r in rows)

    return {"unsafe": count("violated", "shared"), "miss": count("proven", "independent"),
            "confirmed": count("violated", "independent"), "excluded": count("proven", "shared"),
            "inconclusive": len(rows) - count("proven") - count("violated"), "missing": count("missing")}


def check(folder, binary=None):
    results = []
    for row in cases():
        work = folder / "{divider}-{gates}-{domain}".format(**row)
        work.mkdir(parents=True, exist_ok=True)
        (work / "phase.sv").write_bytes((HERE / "phase.sv").read_bytes())
        (work / "mode.sgdc").write_text(sgdc(row))
        macros = ["GATES=" + row["gates"]]
        if row["divider"] == "source":
            macros.append("DIV_SOURCE")
        if binary is None:
            oracle(work, row, macros)
        else:
            status, stop = evaluate(binary, work, macros)
            results.append(dict(row, status=status, stop=stop))
    if binary is None:
        print("Verified 12 RTL schedules, 24 SAT covers and 12 safety proofs.")
        return {}
    with (folder / "results.csv").open("w") as f:
        writer = csv.DictWriter(f, fieldnames=list(results[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(results)
    return counts(results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--oracle", action="store_true")
    parser.add_argument("--svlens", type=Path, action="append", default=[])
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()
    if not args.oracle and not args.svlens:
        parser.error("Select --oracle or --svlens")
    if args.oracle:
        check(args.output / "oracle")
    summaries = []
    for i, path in enumerate(args.svlens, 1):
        result = check(args.output / f"{i}-{path.name}", path.resolve())
        summaries.append({"binary": str(path), **result})
        print(path, json.dumps(result))
    if summaries:
        (args.output / "summary.json").write_text(json.dumps(summaries, indent=2) + "\n")
    if args.strict and any(r["unsafe"] or r["miss"] or r["missing"] or r["confirmed"] != 6 for r in summaries):
        raise SystemExit("Invalid or missing verdict. See results.csv.")
