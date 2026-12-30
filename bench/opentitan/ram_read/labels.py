"""Fixed Earlgrey inventory for synchronous RAM reads deeper than 256 words."""

import csv
from typing import NamedTuple

from bench.opentitan.flash_write.labels import BANKS, targets
from bench.opentitan.hold_flash.flash import TOP


class Port(NamedTuple):
    scope: str
    width: int
    depth: int
    prefix: str = ""

    @property
    def size(self):
        return self.width

    @property
    def capture(self):
        return self.scope + self.prefix + "rdata_o"

    @property
    def clock(self):
        return self.scope + "clk_" + self.prefix + "i"

    # Transposing the read graph lets the write scorer compare row masks.
    def data(self, i):
        return 1 << i

    def address(self, i):
        return None


def ports():
    for bank in BANKS:
        for scope, _, width, depth, _ in targets(bank):
            yield Port(scope, width, depth)
    yield Port("u_ram1p_ram_main.u_prim_ram_1p_adv.u_mem.", 39, 32768)
    yield Port("u_ram1p_ram_ret_aon.u_prim_ram_1p_adv.u_mem.", 39, 1024)
    yield Port("u_otp_ctrl.u_otp.u_prim_ram_1p_adv.u_mem.", 22, 1024)
    yield Port("u_otbn.u_imem.u_mem.", 39, 1024)
    for reader in ("a_", "b_"):
        yield Port("u_spi_device.u_memory_2p.u_mem.", 36, 1024, reader)
        yield Port("u_usbdev.u_memory_2p.u_mem.", 32, 512, reader)


def inventory():
    pairs = {}
    for port in ports():
        # Both always blocks update the same array. Either read can see a
        # previous write from either block, independent of the read clock.
        for writer in (("mem[a_addr_i]", "mem[b_addr_i]") if port.prefix else ("mem",)):
            pairs[f"{TOP}.{port.scope}{writer}", f"{TOP}.{port.capture}"] = port
    return pairs


def export(path):
    with path.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(("source", "dest", "column", "width", "rows", "capture_mask_hex"))
        for (src, dst), p in inventory().items():
            for i in range(p.width):
                writer.writerow((src, dst, i, p.width, p.depth, hex(p.data(i))))
