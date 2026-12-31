"""Earlgrey dual-port write candidates from RTL and flattened write cones."""

import csv
from typing import NamedTuple

from bench.opentitan.hold_flash.flash import TOP
from bench.opentitan.ram_read.labels import ports


class Pin(NamedTuple):
    data: int = 0
    enable: bool = False
    address: int = 0
    select: int = 0
    wired_address: int = 0

    @property
    def control(self):
        return bool(self.enable or self.address or self.select)


class Pair(NamedTuple):
    width: int
    depth: int
    pins: tuple[Pin, ...]

    @property
    def size(self):
        return len(self.pins)

    @property
    def active(self):
        return any(p.data or p.control for p in self.pins)


def target(port):
    return f"{TOP}.{port.scope}mem[{port.prefix}addr_i]"


def payload(width, i):
    # SPI stores each byte beside its parity bit. USB stores the original word.
    if width == 32:
        return 1 << i
    byte, bit = divmod(i, 8)
    return ((1 << bit) | 0x100) << (byte * 9)


def enables(size):
    return (Pin(enable=True),) * size


def bus(port):
    dev = port.scope.split(".")[0] + "."
    prefix = "u_xbar_main.u_asf_29.reqfifo."
    addr = (port.depth - 1).bit_length()
    for base, size in (("u_xbar_peri.u_s1n_30.", 5), (dev + "u_reg.u_socket.", 2)):
        yield base + "dev_select_outstanding", enables(size)
        yield base + "num_req_outstanding", enables(9)
    for name, size in (("fifo_rptr", 2), ("fifo_wptr", 2), ("under_rst", 1)):
        yield dev + "u_tlul2sram.u_reqfifo.gen_normal_fifo." + name, enables(size)
    yield prefix + "sync_wptr.u_sync_2.q_o", enables(3)
    selector = Pin(enable=True, address=port.depth - 1, select=(1 << port.width) - 1)
    yield prefix + "fifo_rptr_q", (selector, selector, Pin(enable=True))
    # A single command change can cancel a write even on a direct address bit.
    # Keep the address wires separate from paired, write-enabled observations.
    word = []
    for i in range(105):
        enable = 7 <= i <= 15 or 53 <= i <= 88 or i in (97, 98, 102, 103, 104)
        data = payload(port.width, i - 21) if 21 <= i < 53 else 0
        wire = 1 << (i - 59) if 59 <= i < 59 + addr else 0
        word.append(Pin(data, enable, wired_address=wire))
    yield prefix + "g_storage_mux.storage", tuple(word) * 4


def spi():
    base = "u_spi_device."
    fw = base + "u_fwmode."
    yield fw + "u_rxf_ctrl.sram_wdata", tuple(Pin(data=payload(36, i)) for i in range(32))
    yield fw + "u_fwmode_arb.gen_arb_ppc.u_reqarb.gen_normal_case.mask", enables(2)
    for signal in ("u_rxf_ctrl.sram_req", "u_rxf_ctrl.sram_write", "u_txf_ctrl.sram_req"):
        yield fw + signal, enables(1)
    yield base + "u_reg.u_control_mode.q", enables(2)
    # Carry propagation can affect every more significant address bit.
    offsets = tuple(Pin(address=(0x3ff << i) & 0x3ff) for i in range(10))
    for name, size in (("u_reg.u_rxf_addr_base.q", 16), ("u_fwmode.u_rxf_ctrl.wptr", 13)):
        yield base + name, (Pin(),) * 2 + offsets + (Pin(),) * (size - 12)
    for name, size in (
        ("cmd_dp_sel_outclk", 6), ("io_mode_outclk", 2), ("u_fwmode.u_txf_ctrl.rptr", 13),
        ("u_readcmd.addr_q", 32), ("u_readcmd.bitcnt", 5), ("u_readcmd.main_st", 4),
        ("u_readcmd.readbuf_idx", 1), ("u_reg.u_cfg_addr_4b_en.q", 1), ("u_reg.u_cfg_rx_order.q", 1),
        ("u_reg.u_txf_addr_base.q", 16), ("u_s2p.bitcnt", 15), ("u_s2p.cnt", 3), ("u_s2p.data_q", 8),
    ):
        yield base + name, (Pin(),) * size


def usb():
    base = "u_usbdev."
    impl = base + "usbdev_impl."
    pe = impl + "u_usb_fs_nb_pe.u_usb_fs_nb_"
    yield impl + "wdata", tuple(Pin(data=1 << i) for i in range(32))
    yield impl + "std_write_q", enables(1)
    yield impl + "out_max_used_q", enables(2) + tuple(Pin(address=1 << i) for i in range(4)) + enables(1)
    yield base + "usbdev_avfifo.fifo_rptr_q", (Pin(address=0x1f0),) * 2 + (Pin(),)
    yield base + "usbdev_avfifo.g_storage_mux.storage", tuple(Pin(address=16 << i) for i in range(5)) * 4
    yield base + "usbdev_sync_ep_cfg.u_sync_2.q_o", enables(12) + (Pin(),) * 24
    for name, size in (("current_xfer_setup_q", 1), ("ep_impl_q", 1), ("nak_out_transfer", 1),
                       ("out_ep_current_o", 4), ("out_xfr_state", 3)):
        yield pe + "out_pe." + name, enables(size)
    # mem_write_o selects mem_waddr and suffices to assert mem_req_o.
    yield impl + "pkt_start_rd", (Pin(),)
    for name, size in (("in_ep_current_o", 4), ("in_ep_get_addr_o", 6), ("in_ep_data_get_o", 1)):
        yield pe + "in_pe." + name, (Pin(),) * size
    for i in range(12):
        yield base + f"u_reg.u_configin_{i}_buffer_{i}.q", (Pin(),) * 5


def inventory():
    pairs = {}
    for p in ports():
        if not p.prefix:
            continue
        sources = bus(p) if p.prefix == "a_" else spi() if p.width == 36 else usb()
        for name, pins in sources:
            pairs[f"{TOP}.{name}", target(p)] = Pair(p.width, p.depth, pins)
    return pairs


def export(path):
    with path.open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("source", "dest", "width", "rows", "offset", "payload_hex", "enable",
                         "active_address_hex", "data_select_hex", "bus_address_wires_hex"))
        for (src, dst), pair in inventory().items():
            for i, pin in enumerate(pair.pins):
                writer.writerow((src, dst, pair.width, pair.depth, i, hex(pin.data), int(pin.enable),
                                 hex(pin.address), hex(pin.select), hex(pin.wired_address)))
