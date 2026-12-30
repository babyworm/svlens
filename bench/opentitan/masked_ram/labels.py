"""Fixed Earlgrey register and FIFO sources for two masked RAM DATA inputs."""

import csv
from functools import cache
from typing import NamedTuple

from bench.opentitan.hold_flash.flash import TOP
from bench.opentitan.icache_write.labels import encoder


@cache
def row_factor(width, depth):
    return ((1 << (width * depth)) - 1) // ((1 << width) - 1)


class Ram(NamedTuple):
    scope: str
    width: int
    depth: int
    granule: int

    def expand(self, mask):
        return mask * row_factor(self.width, self.depth)

    def fold(self, mask):
        # Preserve a partial final block when depth is not a power of two.
        rows = 1
        while rows < self.depth:
            mask |= mask >> (rows * self.width)
            rows *= 2
        return mask & ((1 << self.width) - 1)


class Source(NamedTuple):
    group: str
    ram: Ram
    lanes: tuple[int, ...]
    clock: str
    writers: tuple[str, ...]


DMEM = Ram("u_otbn.u_dmem.u_mem.", 312, 128, 39)
CFG = Ram("u_flash_eflash.u_flash.u_cfg_ram.", 32, 21, 1)
CORE = "u_otbn.u_otbn_core."
WIDE = CORE + "u_otbn_rf_bignum.gen_rf_bignum_ff.u_otbn_rf_bignum_inner."
BASE = CORE + "u_otbn_rf_base.gen_rf_base_ff.u_otbn_rf_base_inner."
STACK = CORE + "u_otbn_rf_base.u_call_stack.stack_storage"


def inventory() -> dict[tuple[str, str], Source]:
    """Expand RTL declarations without consulting graph nodes or detected edges."""
    pairs = {}

    def add(name, source):
        pairs[f"{TOP}.{name}", f"{TOP}.{source.ram.scope}mem"] = source

    for row in range(32):
        for lo in (0, 156):
            part = f"rf[{row}][{lo + 155}:{lo}]"
            lanes = tuple(1 << (lo + i) for i in range(156))
            add(WIDE + f"g_rf[{row}]." + part,
                Source("split", DMEM, lanes, WIDE + "clk_i", (WIDE + part,)))

    # Any one of eight 39-bit lanes can be selected on a narrow write.
    each_lane = sum(1 << (39 * i) for i in range(8))
    narrow = tuple(each_lane << i for i in range(39))
    for row in range(1, 32):
        name = BASE + f"g_rf_flops[{row}].rf_reg_q"
        add(name, Source("base", DMEM, narrow, BASE + "clk_i", (name,)))
    add(STACK, Source("stack", DMEM, narrow * 8, STACK.rsplit(".", 1)[0] + ".clk_i", ()))

    for socket, ram in ((40, DMEM), (32, CFG)):
        fifo = f"u_xbar_main.u_sm1_{socket}.u_devicefifo.reqfifo."
        name = fifo + "gen_normal_fifo."
        payload = [m * each_lane for m in encoder()] if ram == DMEM else [1 << i for i in range(32)]
        slot = [0] * 106
        slot[22:54] = payload
        writers = tuple(name + f"storage[{i}]" for i in range(2))
        add(name + "gen_depth_gt1.storage",
            Source(f"request{ram.width}", ram, tuple(slot * 2), fifo + "clk_i", writers))
    return pairs


def export(path):
    """Port masks include all source offsets, even those with no DATA reach."""
    with path.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(("source", "source_offset", "dest", "port_width", "depth", "data_mask_hex"))
        for (src, dest), item in inventory().items():
            for offset, mask in enumerate(item.lanes):
                writer.writerow((src, offset, dest, item.ram.width, item.ram.depth, hex(mask)))
