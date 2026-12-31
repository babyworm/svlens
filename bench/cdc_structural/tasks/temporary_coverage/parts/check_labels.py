"""Check D inputs separately from the need for a private state bit."""

import argparse
import csv
import json
import sys
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.temporary_coverage import check_labels as oracle
from bench.cdc_structural.tasks.temporary_coverage.parts.designs import FIELDS, cases

LABELS = Path(__file__).with_name("labels.csv")


def check_pins(path, case):
    top = json.loads(path.read_text())["modules"]["top"]
    wires = {s: wire["bits"][0] for s, wire in top["ports"].items()}
    ff, parity = {}, {}
    for cell in top["cells"].values():
        pins = cell["connections"]
        if "Q" in pins:
            ff.update(zip(pins["Q"], pins["D"], strict=True))
        elif cell["type"] in ("$reduce_xor", "$xor", "$_XOR_"):
            bit, = pins["Y"]
            parity[bit] = pins["A"] + pins.get("B", [])
    if case.required:
        # Yosys stores packed offsets least-significant first in either declaration.
        high = top["netnames"]["a"]["bits"][-1]
        if ff[high] != wires["p"]:
            raise ValueError(f"{path}: the previous high bit must come from p")
        wires["a"] = high
    sources = parity.get(ff[wires["q"]], [])
    if sorted(sources) != sorted(wires[s] for s in case.pins["q"]) or ff[wires["snapshot"]] != wires["t"]:
        raise ValueError(f"{path}: wrong D inputs for q or snapshot")


def verify(out):
    suite = list(cases())
    with LABELS.open(newline="") as stream:
        if list(csv.reader(stream)) != [list(FIELDS), *[list(c.label) for c in suite]]:
            raise ValueError("labels.csv and partial-read labels disagree")
    counts, details = Counter(), {}
    for case in suite:
        cwd = out / case.name
        cwd.mkdir(parents=True, exist_ok=True)
        (cwd / "top.sv").write_text(case.rtl)
        for stem, vectors in (("rtl", oracle.RTL), ("binary", oracle.HISTORIES)):
            (cwd / f"{stem}.mem").write_text("\n".join(vectors) + "\n")
            (cwd / f"{stem}_tb.sv").write_text(oracle.stimulus(len(vectors), stem))
        changed = oracle.simulate(cwd, case, "top", oracle.RTL)
        counts.update(designs=1, rtl=len(oracle.RTL), changed_pairs=len(changed))
        record = {"held_bit": case.held_bit, "pins": case.pins, "sensitive_launches": changed}
        for reader in ("native", "slang"):
            record[reader] = oracle.synthesize(cwd, case, reader)
            for stage in oracle.STAGES:
                check_pins(cwd / f"{reader}_{stage}.json", case)
                counts["pin_checks"] += 1
            oracle.simulate(cwd, case, reader, oracle.HISTORIES)
            counts[reader + "_proofs"] += len(list(oracle.proofs(case)))
            counts[reader + "_replays"] += len(oracle.HISTORIES)
        details[case.name] = record
    (out / "inventory.json").write_text(json.dumps(details, indent=2) + "\n")
    return dict(counts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep RTL, traces, SAT proofs and FF inventories")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))


if __name__ == "__main__":
    main()
