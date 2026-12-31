"""Prove Flash ACK control invariants and replay the extracted logic with CXXRTL."""

import argparse
import csv
import hashlib
import json
import os
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_ack.pinned import STAGES
from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

# word_count uses a local import of its sibling flash.py.
sys.path.insert(0, str(HERE.parent / "hold_flash"))
try:
    from bench.opentitan.hold_flash.word_count import share_undef
finally:
    sys.path.pop(0)

FLASH = "u_flash_ctrl.u_flash_hw_if."
LC = "u_lc_ctrl.u_lc_ctrl_fsm."
SYNC = LC + STAGES + "."
REGISTERS = (
    ("s", FLASH + "state_q", 4, 0),
    ("t", FLASH + "rma_state_q", 3, 0),
    ("idx", FLASH + "rma_wipe_idx", 2, 0),
    ("page", FLASH + "page_cnt", 9, 0),
    ("word", FLASH + "word_cnt", 10, 0),
    ("beat", FLASH + "beat_cnt", 1, 0),
    ("good", FLASH + "err_sts", 4, 10),
    ("ack", FLASH + "rma_ack_q", 4, 5),
    ("one", SYNC + "u_sync_1.q_o", 4, 5),
    ("two", SYNC + "u_sync_2.q_o", 4, 5),
)


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Buffer loop")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    def roots(name):
        return [root(b) for b in bits(name)]

    for pin in ("clk_i", "rst_ni"):
        if roots(FLASH + pin) == roots(LC + pin):
            raise ValueError(f"Expected separate Flash and LC {pin}")
    pins, outputs = {}, {}
    for key, signal, width, reset in REGISTERS:
        owner = LC if signal.startswith(LC) else FLASH
        q = roots(signal)
        if len(q) != width:
            raise ValueError(f"Changed width at {signal}")
        data = []
        for i, bit in enumerate(q):
            _, cell, lane = drivers[bit]
            port, params = cell["connections"], cell["parameters"]
            if not (
                cell["type"] == "$aldff"
                and port["Q"][lane] == bit
                and int(params["CLK_POLARITY"], 2)
                and not int(params["ALOAD_POLARITY"], 2)
                and list(map(root, port["CLK"])) == roots(owner + "clk_i")
                and list(map(root, port["ALOAD"])) == roots(owner + "rst_ni")
                and port["AD"][lane] == str((reset >> i) & 1)
            ):
                raise ValueError(
                    f"Unexpected positive-edge FF or async load at {signal}[{i}]"
                )
            data.append(port["D"][lane])
        pins[key] = q
        outputs[key + "_d"] = data

    outputs["copies"] = bits(LC + "lc_flash_rma_ack")
    for signal, expected in (
        ("one_d", pins["ack"]),
        ("two_d", pins["one"]),
        ("copies", pins["two"] * 2),
    ):
        if list(map(root, outputs[signal])) != expected:
            raise ValueError(f"Changed direct ACK lanes in {signal}")

    for key, signal, width in (
        ("init", "init_q", 1),
        ("ready_a", "addr_key_ack_q", 1),
        ("ready_b", "data_key_ack_q", 1),
        ("provision", "provision_en_i", 1),
        ("cnt", "seed_cnt_q", 2),
        ("req", "rma_req", 4),
        ("reseeded", "edn_ack_i", 1),
        ("done", "done_i", 1),
        ("err", "err_i", 1),
        ("wready", "wready_i", 1),
        ("rvalid", "rvalid_i", 1),
        ("observed", "rdata_i", 32),
        ("expected", "prog_data", 64),
    ):
        pins[key] = bits(FLASH + signal)
        if len(pins[key]) != width:
            raise ValueError(f"Changed boundary width at {signal}")
    outputs["err_set"] = bits(FLASH + "err_sts_set")
    outputs["wipe_done"] = bits(FLASH + "rma_wipe_done")
    outputs["page_end"] = bits(FLASH + "end_page")
    fixed = [b for word in pins.values() for b in word]
    if len(set(fixed)) != len(fixed) or not all(isinstance(b, int) for b in fixed):
        raise ValueError("Overlapping or non-signal inputs")
    targets = [b for word in outputs.values() for b in word]
    cells, extra = cone(drivers, set(fixed), targets, None)
    if extra:
        raise ValueError("Missing controller registers")
    # The induction covers every binary resolution of internal don't-cares.
    cells, pins["dc"] = share_undef(cells, [], max(max(drivers), max(fixed)) + 1)
    return module(cells, pins, outputs)


def generate(out, net):
    files = set(FILELIST.read_text().splitlines())
    for directory in (HERE, HERE.parent / "hold_ack"):
        for row in (directory / "sources.sha256").read_text().splitlines():
            digest, name = row.split()
            path = HERE.parent / name
            if (path.suffix == ".sv" and str(path) not in files) or hashlib.sha256(
                path.read_bytes()
            ).hexdigest() != digest:
                raise ValueError(f"Missing or changed RTL {name}")
    with net.open("rb") as stream:
        cut = extract(json.load(stream)["modules"][TOP])
    (out / "cut.json").write_text(json.dumps({"modules": {"cut": cut}}))
    with (out / "registers.csv").open("w", newline="") as f:
        csv.writer(f, lineterminator="\n").writerows(
            [("pin", "name", "width", "reset"), *REGISTERS]
        )
    return len(cut["ports"]["dc"]["bits"])


def prove(out, width):
    (out / "completion.sv").write_bytes((HERE / "completion.sv").read_bytes())
    commands = (HERE / "prove.ys").read_text().replace("@DC@", str(width))
    witnesses = [out / "coincident.vcd", out / "stale.vcd"]
    for path in witnesses:
        path.unlink(missing_ok=True)
    yosys(out, "prove", commands)
    log = (out / "prove.log").read_text()
    if (
        log.count("SAT proof finished - no model found: SUCCESS!") != 5
        or log.count("SAT proof finished - model found: FAIL!") != 2
        or not all(p.is_file() and p.stat().st_size for p in witnesses)
    ):
        raise ValueError("Missing induction proof or positive control")


def replay(out):
    (out / "walk.cpp").write_bytes((HERE / "walk.cpp").read_bytes())
    yosys(
        out,
        "simulate",
        "read_json cut.json\nprep -top cut\nopt -full\ncheck -assert\nwrite_cxxrtl -O6 -g0 cut.cc\n",
    )
    data = subprocess.check_output(
        ["yosys-config", "--datdir"], text=True, timeout=15
    ).strip()
    runtime = Path(data) / "include/backends/cxxrtl/runtime"
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    subprocess.run(
        [*compiler, "-std=c++17", "-O2", "-I", str(runtime), "walk.cpp", "-o", "walk"],
        cwd=out,
        check=True,
        timeout=90,
    )
    subprocess.run(["./walk"], cwd=out, check=True, timeout=90)


def validate(out):
    observed = out / "observed.csv"
    observed.unlink(missing_ok=True)
    with (HERE / "expected.csv").open() as f:
        expected = list(csv.DictReader(f))
    counts_at = ("entry_tick", "pages", "words", "entries")
    required = [*expected[0], *counts_at, "io_edges", "rises", "ack", "ff1", "ff2"]
    with (out / "walk.csv").open() as f:
        reader = csv.DictReader(f)
        if reader.fieldnames != required:
            raise ValueError("Incomplete or reordered Flash ACK evidence columns")
        rows = list(reader)
    if any(None in r or None in r.values() for r in rows):
        raise ValueError("Malformed Flash ACK evidence row")
    if [r["profile"] for r in rows] != [r["profile"] for r in expected]:
        raise ValueError("Missing or reordered completion profiles")
    labels = []
    for row, target in zip(rows, expected):
        name = row["profile"]
        label = {key: row[key] for key in target}
        entered = name != "no_request"
        success = int(target["ack_edge"]) > 0
        settled = "10" if success else "5"
        counts = tuple(int(row[k]) for k in counts_at)
        if (
            label != target
            or counts != ((8, 513, 131328, 3) if entered else (0, 0, 0, 0))
            or int(row["io_edges"]) < 2
            or int(row["rises"]) != int(success)
            or any(row[key] != settled for key in ("ack", "ff1", "ff2"))
        ):
            raise ValueError(f"Unexpected Flash ACK evidence for {name}: {row}")
        labels.append(label)
    with observed.open("w", newline="") as f:
        writer = csv.DictWriter(f, list(expected[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(labels)


def run(out, net):
    if out.resolve() == HERE:
        raise ValueError("Use a separate output directory for generated files")
    out.mkdir(parents=True, exist_ok=True)
    for name in ("observed.csv", "events.csv", "walk.csv"):
        (out / name).unlink(missing_ok=True)
    prove(out, generate(out, net))
    replay(out)
    validate(out)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument(
        "--net", type=Path, required=True, help="Trusted flattened pinned Earlgrey JSON"
    )
    cli.add_argument("--output", type=Path, required=True)
    args = cli.parse_args()
    run(args.output, args.net)
