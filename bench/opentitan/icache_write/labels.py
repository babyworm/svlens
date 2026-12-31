"""Ibex fill-buffer Q to instruction cache write DATA at the SRAM boundary."""

import csv
from itertools import product
from pathlib import Path

CORE = "u_rv_core_ibex.u_core."
CACHE = CORE + "u_ibex_core.if_stage_i.gen_icache.icache_i."
BANKS = [CORE + f"gen_rams.gen_rams_inner[{way}].data_bank." for way in range(2)]
LINE = 78
DEPTH = 256


def encoder():
    """A source bit reaches its own data position and three parity positions."""
    masks = []
    with Path(__file__).with_name("encoder.csv").open(newline="") as table:
        for row in csv.DictReader(table):
            i = int(row["source_offset"])
            taps = list(map(int, row["parity_offsets"].split()))
            if (i != len(masks) or len(set(taps)) != 3 or taps != sorted(set(taps))
                    or not set(taps) <= set(range(32, 39))):
                raise ValueError(f"Invalid parity offsets at bit {i}")
            masks.append((1 << i) | sum(1 << j for j in taps))
    if len(masks) != 32:
        raise ValueError("Incomplete 32-bit encoder table")
    return masks


def inventory():
    # Each procedural writer is a separate source, with bit offsets local to its beat.
    masks = encoder()
    truth = {}
    for fb, beat in product(range(4), range(2)):
        source = CACHE + f"gen_fbs[{fb}].gen_data_buf[{beat}].fill_data_q"
        for bank in BANKS:
            truth["top_earlgrey." + source, "top_earlgrey." + bank + "mem"] = [
                m << (beat * 39) for m in masks
            ]
    return truth


def export(path):
    with path.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(("source", "source_offset", "dest", "write_lane", "role", "sensitizable_at_cut"))
        for (src, dst), masks in inventory().items():
            for i, mask in enumerate(masks):
                for j in range(LINE):
                    live = (mask >> j) & 1
                    writer.writerow((src, i, dst, j, "data" if live else "absent", live))
