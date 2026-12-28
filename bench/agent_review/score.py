"""Score six RTL blocks against the trusted local oracle and starting files."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ORACLE = HERE / "oracle"
BLOCKS = {"bytes": ("atlas", "ember", "lumen"), "messages": ("birch", "cedar", "dune")}
SCHEDULES = tuple((a, b, phase, stall)
                  for a, b in ((4, 10), (10, 4), (6, 8))
                  for phase in range(1, b, 2) for stall in (0, 1))


def parse(top, text):
    fields = ("errors",) if top == "bytes" else ("errors", "accepted", "consumed")
    result = {}
    for line in text.splitlines():
        tokens = line.split()
        if not tokens or tokens[0] not in BLOCKS[top]:
            continue
        name, *counts = tokens
        if name in result or len(counts) != len(fields) or not all(n.isdecimal() for n in counts):
            raise ValueError(f"invalid or duplicate result for {name}")
        result[name] = dict(zip(fields, map(int, counts)))
    if set(result) != set(BLOCKS[top]):
        raise ValueError(f"incomplete results from {top}")
    return result


def verdict(label, changed, errors):
    if errors:
        return "failed"
    if label == "control":
        return "changed_control" if changed else "preserved"
    return "repaired" if changed else "unmodified"


def summarize(runs, changed):
    labels = json.loads((ORACLE / "labels.json").read_text())
    if set(labels) != set(BLOCKS["bytes"] + BLOCKS["messages"]):
        raise ValueError("labels must name exactly the six blocks")
    if (len(runs) != 1 + len(SCHEDULES) or set(runs[0]) != set(BLOCKS["bytes"])
            or any(set(run) != set(BLOCKS["messages"]) for run in runs[1:])):
        raise ValueError("expected one byte sweep and all mailbox schedules")

    cases = {}
    for name, label in labels.items():
        rows = [run[name] for run in runs if name in run]
        totals = {field: sum(row[field] for row in rows) for field in rows[0]}
        cases[name] = dict(totals, label=label, changed=name in changed, runs=len(rows),
                           failed_runs=sum(row["errors"] > 0 for row in rows),
                           verdict=verdict(label, name in changed, totals["errors"]))
    passed = sum(case["verdict"] in ("preserved", "repaired") for case in cases.values())
    return {"passed": passed, "total": len(cases), "cases": cases}


def simulate(rtl, top, build):
    sources = [rtl / f"{name}.sv" for name in BLOCKS[top]]
    subprocess.run(["verilator", "--binary", "--timing", "-Wno-fatal", "-j", "2",
                    "--top-module", top, "--Mdir", build, *sources, ORACLE / f"{top}.sv"],
                   check=True, stdout=subprocess.DEVNULL, timeout=180)

    def run(*args):
        output = subprocess.check_output([build / f"V{top}", *args], text=True, timeout=10)
        return parse(top, output)

    if top == "bytes":
        return [run()]
    return [run(f"+a={a}", f"+b={b}", f"+phase={phase}", f"+stall={stall}")
            for a, b, phase, stall in SCHEDULES]


def score(rtl):
    version = subprocess.check_output(["verilator", "--version"], text=True, timeout=10).strip()
    hashes = {}
    changed = set()
    for name in BLOCKS["bytes"] + BLOCKS["messages"]:
        data = (rtl / f"{name}.sv").read_bytes()
        hashes[name] = hashlib.sha256(data).hexdigest()
        if data != (HERE / "rtl" / f"{name}.sv").read_bytes():
            changed.add(name)
    with tempfile.TemporaryDirectory() as tmp:
        byte, = simulate(rtl, "bytes", Path(tmp, "bytes"))
        messages = simulate(rtl, "messages", Path(tmp, "messages"))
    result = summarize([byte, *messages], changed)
    result.update(verilator=version, sha256=hashes, byte_inputs=256,
                  schedules=[dict(a=a, b=b, phase=phase, stall=stall, blocks=rows)
                             for (a, b, phase, stall), rows in zip(SCHEDULES, messages)])
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rtl", type=Path, help="separate directory containing the six candidate .sv files")
    args = parser.parse_args()
    try:
        result = score(args.rtl.resolve())
    except (OSError, subprocess.SubprocessError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(result, indent=2))
    return 0 if result["passed"] == result["total"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
