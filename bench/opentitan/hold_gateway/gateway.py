"""Extract the full Earlgrey PLIC gateway and check its conditional captures."""

import argparse
import json
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent
FILELIST = ROOT.parent / "filelists/top_earlgrey.f"
sys.path.insert(0, str(ROOT.parent))
from hold_plic import plic
from hold_reference import observe, reference

PREFIX = f"{plic.TOP}.{plic.GW}"
RECEIVERS = ("ip_o", "ia")
WIDTH = 180


def cut(top):
    names = top["netnames"]
    ports = {}
    for name in (
        "clk_i",
        "rst_ni",
        "src_i",
        "le_i",
        "claim_i",
        "complete_i",
        "src_q",
        *RECEIVERS,
    ):
        bits = names[plic.GW + name]["bits"]
        direction = "output" if name in ("src_q", *RECEIVERS) else "input"
        if len(bits) != (1 if name in ("clk_i", "rst_ni") else WIDTH):
            raise ValueError(f"Unexpected {name} width")
        ports[name] = {"direction": direction, "bits": bits}
    # Slang assembles the per-lane requests through an anonymous buffer.
    request = names[plic.GW + "set"]["bits"]
    cells = {
        k: c
        for k, c in top["cells"].items()
        if "/rv_plic_gateway.sv:" in c.get("attributes", {}).get("src", "")
        or (c["type"] == "$buf" and c["connections"]["Y"] == request)
    }
    flops = [c for c in cells.values() if c["type"] == "$aldff"]
    if len(flops) != 3:
        raise ValueError("Expected exactly three register banks")
    for name in RECEIVERS:
        (ff,) = [c for c in flops if c["connections"]["Q"] == ports[name]["bits"]]
        con, params = ff["connections"], ff["parameters"]
        if (
            con["CLK"] != ports["clk_i"]["bits"]
            or con["ALOAD"] != ports["rst_ni"]["bits"]
            or con["AD"] != ["0"] * WIDTH
            or int(params["CLK_POLARITY"], 2) != 1
            or int(params["ALOAD_POLARITY"], 2) != 0
        ):
            raise ValueError(f"Unexpected clock or reset for {name}")
    return {"modules": {"gateway": {"ports": ports, "cells": cells, "netnames": {}}}}


def references(routes):
    seen = set()
    rows = []
    for route in routes:
        lane = route["plic_id"]
        key = route["source"], route["source_bit"]
        if key in seen or not 1 <= lane < WIDTH or route["dest"] != PREFIX + "src_q":
            raise ValueError(f"Ambiguous gateway route {route}")
        seen.add(key)
        # The SAT law is lane-local. Keep one other live lane per positive
        # control. These controls never count as separate register pairs.
        for name in RECEIVERS:
            rows.append(
                dict(
                    route,
                    dest=PREFIX + name,
                    dest_bit=lane,
                    control_dest_bit=(lane - 1 + WIDTH // 2) % (WIDTH - 1) + 1,
                )
            )
    return rows


def score(rows, crossings):
    pairs = reference(("gateway", row) for row in rows)
    return list(observe(pairs, crossings))


def invalidate(out):
    for name in ("endpoints.csv", "observations.csv"):
        (out / name).unlink(missing_ok=True)


def prove(out):
    invalidate(out)
    with (out / "gateway.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-T", "-s", str(ROOT / "gateway.ys")],
            cwd=out,
            check=True,
            stdout=log,
            stderr=subprocess.STDOUT,
            timeout=120,
        )
    if (out / "gateway.log").read_text().count(
        "SAT proof finished - no model found: SUCCESS!"
    ) != 2:
        raise ValueError("Incomplete gateway proofs")


def generate(filelist, out):
    out.mkdir(parents=True, exist_ok=True)
    invalidate(out)
    plic.gateway_source(filelist)
    with tempfile.TemporaryDirectory(dir=out) as temp:
        work = Path(temp)
        (work / "earlgrey.f").symlink_to(filelist.resolve())
        commands = (
            f"read_slang --top {plic.TOP} --single-unit --ignore-assertions -F earlgrey.f; "
            "flatten; write_json -noscopeinfo net.json"
        )
        subprocess.run(
            ["yosys", "-m", "slang", "-Q", "-T", "-q", "-p", commands],
            cwd=work,
            check=True,
            timeout=150,
        )
        top = json.loads((work / "net.json").read_bytes())["modules"][plic.TOP]
        rows = references(plic.extract(top))
        (out / "gateway.json").write_text(json.dumps(cut(top)))
        del top
    if len(rows) != 382 or {r["plic_id"] for r in rows} != set(range(1, WIDTH)):
        raise ValueError("Incomplete gateway population")
    (out / "monitor.sv").write_bytes((ROOT / "monitor.sv").read_bytes())
    prove(out)
    plic.write(out / "endpoints.csv", rows)
    return rows


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--filelist", type=Path, default=FILELIST)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--report", type=Path)
    args = cli.parse_args()
    rows = generate(args.filelist, args.output)
    print("Gateway bit paths", len(rows))
    if args.report:
        outcomes = score(rows, json.loads(args.report.read_bytes())["crossings"])
        plic.write(args.output / "observations.csv", outcomes)
        print("Register pairs", Counter((r["result"], r["hold"]) for r in outcomes))


if __name__ == "__main__":
    main()
