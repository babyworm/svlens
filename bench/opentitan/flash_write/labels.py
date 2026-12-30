"""Declare all same-bank command FIFO and read-data sources for the flash RAMs."""

import csv
from typing import NamedTuple

from bench.opentitan.hold_flash.flash import TOP

BANKS = tuple(f"u_flash_eflash.u_flash.gen_prim_flash_banks[{i}].u_prim_flash_bank." for i in range(2))
FIFO = "u_cmd_fifo.gen_normal_fifo."


class Pair(NamedTuple):
    fifo: bool
    width: int
    depth: int
    offset: int

    @property
    def size(self):
        return 202 if self.fifo else 76

    @property
    def abits(self):
        return (self.depth - 1).bit_length()

    def data(self, i):
        local = (i % 101) - self.offset
        return (1 << local) if 0 <= local < self.width else 0

    def address(self, i):
        # Only the 16 address bits per FIFO slot enter this score.
        local = (i % 101) - 79
        if self.fifo and 0 <= local < 16:
            return (1 << self.width) - 1 if local < self.abits else 0
        return None


def targets(bank):
    for info in (None, 0, 1, 2):
        scope = "u_mem" if info is None else f"gen_info_types[{info}].u_info_mem"
        # All three info types instantiate the maximum physical depth.
        depth = 65536 if info is None else 2560
        for suffix, width, offset in (("", 64, 0), ("_meta", 12, 64)):
            yield bank + scope + suffix + ".", info, width, depth, offset


def inventory():
    pairs = {}
    for bank in BANKS:
        for scope, _, w, d, lo in targets(bank):
            for fifo, src in ((True, FIFO + "gen_depth_gt1.storage"), (False, "rd_data_q")):
                pairs[f"{TOP}.{bank}{src}", f"{TOP}.{scope}mem"] = Pair(fifo, w, d, lo)
    return pairs


def export(path):
    with path.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(("source", "offset", "dest", "width", "depth", "data_mask", "address_control_mask"))
        for (src, dst), pair in inventory().items():
            for i in range(pair.size):
                address = pair.address(i)
                writer.writerow((src, i, dst, pair.width, pair.depth, hex(pair.data(i)),
                                 "" if address is None else hex(address)))
