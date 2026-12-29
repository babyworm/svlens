"""Verify source bit support at the actual Earlgrey interrupt and retention D pins."""

import argparse
import json
import subprocess
import sys
import tempfile
from functools import cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import TOP, cone, index, module
from bench.opentitan.i2c_index.check_index import check_sources, top_pairs


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        while (driver := drivers.get(bit)) and driver[1]["type"] == "$buf":
            _, cell, lane = driver
            bit = cell["connections"]["A"][lane]
        return bit

    def ff(name, width, owner):
        word = bits(name)
        _, cell, _ = drivers[word[0]]
        p = cell["connections"]
        if not (
            cell["type"] == "$aldff"
            and len(word) == width
            and word == p["Q"]
            and root(p["CLK"][0]) == root(bits(owner + ".clk_i")[0])
            and root(p["ALOAD"][0]) == root(bits(owner + ".rst_ni")[0])
            and int(cell["parameters"]["CLK_POLARITY"], 2)
            and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
        ):
            raise ValueError(f"Unexpected clock, reset or FF shape at {name}")
        return p

    idx, other, irq = [], [], []
    for i in range(3):
        owner = f"u_i2c{i}"
        fsm = owner + ".i2c_core.u_i2c_fsm."
        reg = owner + ".u_reg."
        idx.extend(ff(fsm + "bit_idx", 4, owner)["Q"])
        idx.extend(ff(fsm + "bit_index", 3, owner)["Q"])
        irq.extend(ff(reg + "u_intr_state_sda_interference.q", 1, owner)["D"])
        # Stop at FIFO data, synchronized SDA and software writes.
        for port in ("fmt_byte_i", "tx_fifo_rdata_i", "sda_i"):
            other.extend(bits(fsm + port))
        for field in ("intr_state", "intr_test"):
            for port in ("we", "wd"):
                other.extend(bits(f"{reg}{field}_sda_interference_{port}"))

    pinmux = "u_pinmux_aon"
    mio = ff(pinmux + ".mio_oe_retreg_q", 47, pinmux)
    sleep = bits(pinmux + ".sleep_en_i")
    if len(sleep) != 1 or root(sleep[0]) != root(bits("pwrmgr_aon_low_power")[0]):
        raise ValueError("Unexpected pinmux sleep source")
    # Retain the actual I2C mux lanes through override, inversion and sleep logic.
    periph = bits(pinmux + ".periph_to_mio_oe_i")
    for i, lane in enumerate((32, 34, 36)):
        if root(periph[lane]) != root(bits(f"u_i2c{i}.cio_sda_en_o")[0]):
            raise ValueError(f"Unexpected SDA enable source for MIO lane {lane}")
    other.extend(bit for j, bit in enumerate(periph) if j not in (32, 34, 36))
    cut = idx + other + sleep + mio["Q"]
    inputs = set(cut)
    if len(inputs) != len(cut) or not all(isinstance(b, int) for b in inputs):
        raise ValueError("Unexpected alias or constant at a cut input")
    cells, regs = cone(drivers, inputs, irq + mio["D"], None)
    pins = {"idx": idx, "sleep_en": sleep, "previous": mio["Q"], "other": other + sorted(regs)}
    return module(cells, pins, {"irq": irq, "mio": mio["D"]})


def trace(mapped):
    drivers = index(mapped)
    ports = {k: v["bits"] for k, v in mapped["ports"].items()}
    labels = [
        (f"{TOP}.u_i2c{bank}.i2c_core.u_i2c_fsm.{src}", i)
        for bank in range(3)
        for src, width in (("bit_idx", 4), ("bit_index", 3))
        for i in range(width)
    ]
    idx = dict(zip(ports["idx"], labels, strict=True))
    ignored = set(ports["other"] + ports["sleep_en"] + ports["previous"]) | {"0", "1", "x"}

    @cache
    def sources(bit):
        if bit in ignored:
            return set()
        if bit in idx:
            return {idx[bit]}
        _, cell, _ = drivers[bit]
        pins = cell["connections"]
        if any(len(v) != 1 for v in pins.values()) or cell["type"] not in (
            "$_MUX_",
            "$_AND_",
            "$_OR_",
            "$_XOR_",
            "$_NOT_",
        ):
            raise ValueError(f"Unexpected mapped gate {cell['type']}")
        return set.union(*(sources(v[0]) for p, v in pins.items() if cell["port_directions"][p] == "input"))

    outputs = {
        f"{TOP}.u_i2c{bank}.u_reg.u_intr_state_sda_interference.q": [bit]
        for bank, bit in enumerate(ports["irq"])
    }
    outputs[f"{TOP}.u_pinmux_aon.mio_oe_retreg_q"] = ports["mio"]
    expected = {(src, dst): pins for src, dst, pins in top_pairs()}
    observed = {key: set() for key in expected}
    for dst, word in outputs.items():
        for j, bit in enumerate(word):
            for src, i in sources(bit):
                observed[src, dst].add((i, j))
    for key, pins in expected.items():
        if observed[key] != pins:
            raise ValueError(f"Unexpected pin differences at {key}: {observed[key] ^ pins}")


def verify(cut):
    with tempfile.TemporaryDirectory(prefix="i2c_d_") as folder:
        tmp = Path(folder)
        (tmp / "cut.json").write_text(json.dumps({"modules": {"slice": cut}}))
        (tmp / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
        width = len(cut["ports"]["other"]["bits"])
        script = f"""read_json cut.json
techmap
opt_expr
opt_clean
check -assert
write_json gates.json
read_verilog -sv -D WIDTH={width} miter.sv
hierarchy -top miter
flatten
techmap
opt_expr
opt_merge
opt_clean
check -assert
sat -verify -prove forbidden 0
sat -verify -set sleep_en 0 -prove retained 1
"""
        for i in range(21):
            bank, offset = divmod(i, 7)
            if offset == 3:
                continue
            expected = (1 << bank) if offset > 3 else 0
            # Disprove a constant-zero witness for each positive isolated toggle.
            script += (
                f"sat -set sleep_en 1 -set-def-inputs -set-def witness -falsify -prove witness 0 "
                f"-set expected {expected} -set toggle {1 << i}\n"
            )
        (tmp / "check.ys").write_text(script)
        subprocess.run(["yosys", "-q", "-s", "check.ys"], cwd=tmp, check=True, timeout=180)
        trace(json.loads((tmp / "gates.json").read_bytes())["modules"]["slice"])
    print("Verified 21 source bits at 50 D pins, sleep-disabled retention and 18 bit-flip witnesses")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, required=True, help="Flattened Yosys-Slang netlist")
    parser.add_argument("--checkout", type=Path, required=True, help="Pinned OpenTitan checkout")
    args = parser.parse_args()
    check_sources(args.checkout)
    with args.net.open() as stream:
        retained = extract(json.load(stream)["modules"][TOP])
    verify(retained)
