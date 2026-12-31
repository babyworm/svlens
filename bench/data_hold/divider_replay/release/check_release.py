# SPDX-License-Identifier: MIT
"""Check divider release with independent RTL, SAT and PDR or score svlens binaries."""

import argparse
import csv
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[3] / "tests/cdc/hold/clock_controls.sv"


def cases():
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 8 or len({r["case"] for r in rows}) != len(rows):
        raise ValueError("Missing or duplicate release case")
    return rows


def design(row):
    text = SOURCE.read_text()
    high, blocked = row["local_active"] == "1", row["variant"] == "blocked"
    if high:
        text = text.replace("negedge sync2", "posedge sync2").replace("!sync2", "sync2")
        text = text.replace("sync1 <= 0; sync2 <= 0;", "sync1 <= 1; sync2 <= 1;")
    level = int(high) if blocked else 1 - int(high)
    text = text.replace("else begin sync1 <= 1;", f"else begin sync1 <= {level};")
    if row["variant"] == "third":
        text = text.replace("logic ready,", "logic [1:0] arm;\n    logic ready,")
        text = text.replace("begin stage1 <= 0;", "begin arm <= 0; stage1 <= 0;")
        text = text.replace("begin stage1 <= payload;", "begin arm <= arm + 1'b1; if (arm == 2) stage1 <= payload;")
    if row["primary_active"] == "1":
        text = text.replace("negedge rst_n", "posedge rst").replace("!rst_n", "rst").replace("rst_n", "rst")
    return text


def sgdc(row):
    lines = ["current_design clock_controls", "clock -name s -domain DATA -period 10 -edge {0 5}",
             "clock -name p -domain PARENT -period 10 -edge {0 5}"]
    if row["roots"] != "two":
        domain = "PARENT" if row["roots"] == "shared" else "AUX"
        lines.append(f"clock -name aux -domain {domain} -period 10 -edge {{0 5}}")
    active = row["primary_active"]
    name = "rst" if active == "1" else "rst_n"
    lines += [f"reset -name {name} -value {active} -async", "set_case_analysis -name mode -value 0"]
    return "\n".join(lines) + "\n"


def run(work, cmd, log, tool=False):
    with (work / log).open("w") as f:
        p = subprocess.run(cmd, cwd=work, stdout=f, stderr=subprocess.STDOUT, timeout=90, check=False)
    if p.returncode and not (tool and 0 < p.returncode <= 254):
        raise ValueError(f"Command failed. See {work / log}")
    return (work / log).read_text()


def valid_ticks(row, hold):
    replay = hold.get("divider_replay", {})
    ticks = replay.get("ticks", [])
    steps = [t.get("step", 0) for t in ticks]
    primary = int(row["primary_active"])
    reset = "clock_controls.rst" if primary else "clock_controls.rst_n"
    release = {"register": "clock_controls.sync2", "active": int(row["local_active"]), "parent_edge": 2}
    return (bool(steps) and steps[0] >= 1 and steps == sorted(set(steps))
            and replay.get("reset") == reset and replay.get("reset_active") == primary
            and replay.get("release") == release
            and steps[-1] == len(hold["trace"])
            and replay.get("parent_clock") == "clock_controls.p"
            and replay.get("generated_clock") == "clock_controls.div"
            and replay.get("parent_event") == replay.get("generated_event") == "posedge"
            and [t.get("parent_edges") for t in ticks] == [3] + [2] * (len(ticks) - 1)
            and (row["variant"] != "third" or len(ticks) % 4 == 3))


def valid_wave(text, hold):
    """Check logical parent counts on every step, including non-divider events."""
    header, _, body = text.partition("$enddefinitions $end")
    ids = {parts[4]: parts[3] for line in header.splitlines()
           if line.startswith("$var ") and len(parts := line.split()) >= 6}
    if not {"parent_edges", "dest_edge"} <= ids.keys():
        return False
    counts = {t["step"]: t["parent_edges"] for t in hold["divider_replay"]["ticks"]}
    frames = {}
    value = event = None
    for block in body.split("\n#")[1:]:
        stamp, *updates = block.splitlines()
        for line in updates:
            if line.startswith("b") and line.endswith(" " + ids["parent_edges"]):
                bits = line[1:].split()[0]
                value = int(bits, 2) if set(bits) <= {"0", "1"} else None
            if line[1:] == ids["dest_edge"]:
                event = line[0]
        frames[stamp] = value, event
    return all(frames.get(str(step * 10)) == (counts.get(step, 0), str(int(step in counts)))
               for step in range(len(hold["trace"]) + 1))


def evaluate(work, row, binary):
    flags = ["-D", "TWO"] if row["roots"] == "two" else []
    run(work, [str(binary), "cdc", "--top", "clock_controls", "clock_controls.sv", *flags,
               "--sgdc", "mode.sgdc", "--data-hold-direct", "clock_controls.stage1",
               "--data-hold-vcd", "waves", "--format", "json", "-q", "-o", "."], "tool.log", True)
    data = json.loads((work / "cdc_report.json").read_text())
    cross = [c for c in data["crossings"] if c["source"] == "clock_controls.payload"
             and c["dest"] == "clock_controls.stage1"]
    if not cross:
        return dict(row, status="missing", ticks="", blocker="")
    item, = cross
    hold = item.get("hold_check", {})
    status = hold.get("status", "not_checked")
    ticks = ""
    if status == "violated":
        witness = work / hold.get("vcd", "")
        valid = (hold.get("trace") and witness.is_file() and valid_ticks(row, hold)
                 and valid_wave(witness.read_text(), hold))
        ticks = "valid" if valid else "invalid"
    elif hold.get("trace") or hold.get("vcd"):
        raise ValueError(f"Unexpected witness in {work}")
    return dict(row, status=status, ticks=ticks, blocker=hold.get("clock_replay", {}).get("blocker", ""))


def counts(rows):
    def count(status, test=lambda r: True):
        return sum(r["status"] == status and test(r) for r in rows)

    return {"confirmed": count("violated", lambda r: r["roots"] != "shared" and
                               r["first_load_p"] != "0" and r["ticks"] == "valid"),
            "shared": count("violated", lambda r: r["roots"] == "shared"),
            "unsafe": count("violated", lambda r: r["first_load_p"] == "0"),
            "excluded": count("proven", lambda r: r["first_load_p"] == "0"),
            "miss": count("proven", lambda r: r["first_load_p"] != "0"),
            "invalid": count("violated", lambda r: r["ticks"] != "valid"),
            "inconclusive": len(rows) - count("proven") - count("violated"), "missing": count("missing")}


def samples(row):
    blocked = row["variant"] == "blocked"
    third = row["variant"] == "third"
    active = int(row["local_active"])
    count = first = second = 0
    for p in range(1, 10):
        div = int(not blocked and p >= 3 and p % 2 == 1)
        payload = 0 if p == 1 else 1 if p <= (5 if third else 3) else 3
        if div:
            count += 1
            second = first
            if not third or count == 3:
                first = payload
        ready = int(row["roots"] != "shared" or p > 1)
        yield (p, active if blocked else 1 - active, active if blocked or p == 1 else 1 - active,
               ready, div, count, payload, first, second)


def oracle(work, row):
    shared = int(row["roots"] == "shared")
    third = int(row["variant"] == "third")
    macros = ["TWO"] if row["roots"] == "two" else []
    run(work, ["iverilog", "-g2012", "-s", "replay", "-o", "sim",
               f"-Preplay.ACTIVE={row['primary_active']}", f"-Preplay.SHARED={shared}",
               f"-Preplay.THIRD={third}", *("-D" + s for s in macros),
               "clock_controls.sv", str(HERE / "replay.sv")], "compile.log")
    text = run(work, ["vvp", "sim"], "rtl.log")
    actual = [tuple(map(int, line.split()[1:])) for line in text.splitlines() if line.startswith("P ")]
    first = next((s[0] for s in actual if s[-2]), 0)
    if actual != list(samples(row)) or first != int(row["first_load_p"]):
        raise ValueError(f"RTL mismatch in {work}")

    rtl = design(row).replace("endmodule", (HERE / "monitor.svh").read_text() + "\nendmodule")
    (work / "formal.sv").write_text(rtl)
    if shared:
        macros.append("SHARED")
    if row["primary_active"] == "1":
        macros.append("ACTIVE_HIGH")
    if row["variant"] == "blocked":
        macros.append("BLOCKED")
    if row["local_active"] == "1":
        macros.append("LOCAL_HIGH")
    defs = " ".join("-D" + m for m in macros)
    read = f"read_verilog -formal -sv {defs} formal.sv"
    final = 3 if first else 0
    early = int(row["early_aux"] == "possible")
    (work / "cover.ys").write_text(f"""{read}
prep -top clock_controls
clk2fflogic
opt -full
check -assert
sat -seq 26 -set-init-def -set-def-inputs -set-assumes -set-at 26 parent_count 9 -set-at 26 early_aux {early} -set-at 26 payload 3 -set-at 26 stage1 {final} -set-at 26 stage2 {final} -show p,s,aux,parent_count,early_aux,sync1,sync2,div,payload,stage1,stage2 -dump_vcd cover.vcd
""")
    log = run(work, ["yosys", "-Q", "-s", "cover.ys"], "cover.log")
    if "SAT solving finished - model found:" not in log or not (work / "cover.vcd").stat().st_size:
        raise ValueError(f"Missing positive or nonvacuity cover in {work}")
    (work / "safety.sby").write_text(f"""[options]
mode prove
multiclock on
timeout 60
[engines]
abc pdr
[script]
read_verilog -formal -sv -DPROVE {defs} formal.sv
prep -top clock_controls
[files]
formal.sv
""")
    log = run(work, ["sby", "-f", "safety.sby"], "proof.log")
    if "DONE (PASS, rc=0)" not in log:
        raise ValueError(f"No PDR proof in {work}")


def check(folder, binary=None):
    folder.mkdir(parents=True)
    results = []
    for row in cases():
        work = folder / row["case"]
        work.mkdir()
        (work / "clock_controls.sv").write_text(design(row))
        (work / "mode.sgdc").write_text(sgdc(row))
        if binary is None:
            oracle(work, row)
        else:
            results.append(evaluate(work, row, binary))
    if binary is None:
        print("Verified 8 RTL schedules, 8 SAT covers and 8 PDR proofs.")
        return {}
    with (folder / "results.csv").open("w") as f:
        writer = csv.DictWriter(f, fieldnames=list(results[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(results)
    return counts(results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--oracle", action="store_true")
    parser.add_argument("--svlens", type=Path, action="append", default=[])
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()
    if not args.oracle and not args.svlens:
        parser.error("Select --oracle or --svlens")
    if args.oracle:
        check(args.output / "oracle")
    summaries = []
    for index, path in enumerate(args.svlens, 1):
        result = check(args.output / f"{index}-{path.name}", path.resolve())
        summaries.append({"binary": str(path), **result})
        print(path, json.dumps(result))
    if summaries:
        (args.output / "summary.json").write_text(json.dumps(summaries, indent=2) + "\n")
    if args.strict and any(r["unsafe"] or r["miss"] or r["missing"] or r["invalid"]
                           or r["confirmed"] != 5 for r in summaries):
        raise SystemExit("Invalid or missing release evidence. See results.csv.")
