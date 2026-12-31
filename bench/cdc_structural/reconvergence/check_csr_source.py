"""Confirm the reduced CSR addresses and field locations in the pinned OpenTitan checkout."""
import argparse
import re
from pathlib import Path


def check(folder, ip, count, expected):
    pkg = (folder / f"{ip}_reg_pkg.sv").read_text()
    top = (folder / f"{ip}_reg_top.sv").read_text()
    offsets = {k: int(v, 16) for k, v in re.findall(r"(\w+_OFFSET)\s*=\s*\d+'h\s*([\da-fA-F]+)", pkg)}
    hits = {int(i): offsets[k] for i, k in re.findall(
        r"addr_hit\[\s*(\d+)\] = \(reg_addr == (\w+_OFFSET)\);", top)}
    arms = {int(i): block for i, block in re.findall(
        r"addr_hit\[\s*(\d+)\]: begin(.*?)\n      end", top, re.DOTALL)}
    if (set(hits) != set(range(count)) or len(set(hits.values())) != count or
            hits.keys() != arms.keys() or "unique case (1'b1)" not in top):
        raise ValueError(f"Unexpected decode in {ip}")
    writes = {}
    for i, block in arms.items():
        for bits, field in re.findall(r"reg_rdata_next\[([\d:]+)\] = (\w+_qs);", block):
            writes.setdefault(field, []).append((hits[i], bits))
    for addr, bits, field in expected:
        if writes.get(field) != [(addr, bits)]:
            raise ValueError(f"Unexpected read path for {field}: {writes.get(field)}")
    print(f"{ip}: {count} distinct offsets, {len(expected)} checked fields")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="OpenTitan tree containing hw/")
    hw = parser.parse_args().checkout / "hw"
    adc = [(0x64, "11:2", "adc_chn_val_0_adc_chn_value_0_qs"),
           (0x68, "11:2", "adc_chn_val_1_adc_chn_value_1_qs"),
           (0x78, "8", "adc_intr_status_oneshot_qs")]
    check(hw / "ip/adc_ctrl/rtl", "adc_ctrl", 31, adc)
    pinmux = []
    for i in range(8):
        pinmux.extend([(0x96c, str(i), f"wkup_cause_cause_{i}_qs"),
                       (0x56c, str(i), f"mio_pad_sleep_status_0_en_{i}_qs"),
                       (0x570, str(i), f"mio_pad_sleep_status_1_en_{32 + i}_qs"),
                       (0x7a8, str(i), f"dio_pad_sleep_status_en_{i}_qs")])
    check(hw / "top_earlgrey/ip/pinmux/rtl/autogen", "pinmux", 604, pinmux)
    usb = [(0, "6", "intr_state_link_resume_qs"), (0, "7", "intr_state_av_empty_qs"),
           (0x10, "10:0", "usbstat_frame_qs")]
    check(hw / "ip/usbdev/rtl", "usbdev", 30, usb)


if __name__ == "__main__":
    main()
