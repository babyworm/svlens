"""Prove the local MIO selector and output equations on flattened Earlgrey RTL."""

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import TOP, cone, index, module

PIN = "u_pinmux_aon."
REG = PIN + "u_reg."
TAP = PIN + "u_pinmux_strap_sampling."
PWM = "u_pwm_aon.u_pwm_core."
SPI = "u_spi_host1.u_spi_core.u_fsm."


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def root(bit):
        while (driver := drivers.get(bit)) and driver[1]["type"] == "$buf":
            _, cell, lane = driver
            bit = cell["connections"]["A"][lane]
        return bit

    def ff(name, clock, width, value):
        q = bits(name)
        cell = drivers[q[0]][1]
        pins = cell["connections"]
        reset = clock.replace("clk_core_i", "rst_core_ni").replace("clk_i", "rst_ni")
        if not (
            cell["type"] == "$aldff"
            and width == len(q)
            and q == pins["Q"]
            and pins["AD"] == [str(value >> k & 1) for k in range(width)]
            and root(pins["CLK"][0]) == root(bits(clock)[0])
            and root(pins["ALOAD"][0]) == root(bits(reset)[0])
            and int(cell["parameters"]["CLK_POLARITY"], 2)
            and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
        ):
            raise ValueError(f"Unexpected FF, reset value or clock for {name}")
        return pins

    clocks = ("u_gpio.clk_i", "u_spi_host1.clk_core_i", "u_pwm_aon.clk_core_i")
    if len({root(bits(name)[0]) for name in clocks}) != 3:
        raise ValueError("Expected three different clock nets")
    for pin, gate in zip(
        clocks, ("io_div4_peri_cg", "io_div2_peri_cg", "aon_powerup_buf"), strict=True
    ):
        if root(bits(pin)[0]) != root(bits(f"u_clkmgr_aon.u_clk_{gate}.clk_o")[0]):
            raise ValueError(f"Unexpected clock source for {pin}")
    inputs = {
        "gpio": ff("u_gpio.cio_gpio_q", clocks[0], 32, 0)["Q"][:1],
        "gpio_en": ff("u_gpio.cio_gpio_en_q", clocks[0], 32, 0)["Q"][:1],
        "csb": ff(SPI + "csb_q", clocks[1], 1, 1)["Q"],
        "phase": ff(PWM + "phase_ctr_q", clocks[2], 16, 0)["Q"],
        "tap": ff(TAP + "tap_strap_q", PIN + "clk_i", 2, 0)["Q"],
        "spi_speed": bits(SPI + "cmd_speed"),
        "reg_we": bits(REG + "reg_we"),
        "reg_error": bits(REG + "reg_error"),
        "addr": bits(REG + "reg_addr"),
        "wdata": bits(REG + "reg_wdata")[:7],
        "sel": [],
        "unlocked": [],
        "sleep": [],
    }
    for word, name in (
        ("pwm_en", "pwm_en"),
        ("invert", "invert"),
        ("blink", "blink_en"),
        ("htbt", "htbt_en"),
        ("delay", "phase_delay"),
        ("duty", "duty_cycle_a"),
        ("resolution", "dc_resn"),
    ):
        inputs[word] = bits(PWM + f"gen_chan_insts[0].u_chan.{name}_i")

    outputs = {"data": bits("mio_out_o"), "oe": bits("mio_oe_o"), "next_sel": []}
    if len(outputs["data"]) != 47 or len(outputs["oe"]) != 47:
        raise ValueError("Expected 47 MIO data and enable bits")
    for k in range(47):
        sel = ff(REG + f"u_mio_outsel_{k}.q", PIN + "clk_i", 7, 2)
        inputs["sel"].extend(sel["Q"])
        outputs["next_sel"].extend(sel["D"])
        lock = ff(REG + f"u_mio_outsel_regwen_{k}.q", PIN + "clk_i", 1, 1)
        inputs["unlocked"].extend(lock["Q"])
        sleep = ff(
            REG + f"u_mio_pad_sleep_status_{k // 32}_en_{k}.q", PIN + "clk_i", 1, 0
        )
        inputs["sleep"].extend(sleep["Q"])

    # Stop unrelated peripherals at the matrix. Keep the actual GPIO,
    # SPI1 and PWM0 logic between their FF outputs and the selected pins.
    inputs["other"] = [
        bit
        for word, live in (("mio_d2p", {0, 51, 62}), ("mio_en_d2p", {0, 38, 51, 62}))
        for i, bit in enumerate(bits(word))
        if i not in live
    ]
    cut = [bit for word in inputs.values() for bit in word]
    if len(set(cut)) != len(cut) or not all(isinstance(bit, int) for bit in cut):
        raise ValueError("Unexpected shorted or constant cut inputs")
    roots = [bit for word in outputs.values() for bit in word]
    cells, registers = cone(drivers, set(cut), roots, None)
    inputs["other"].extend(sorted(registers))
    return module(cells, inputs, outputs)


def run(net, out, yosys, checkout=None):
    if checkout:
        for line in (HERE / "sources.sha256").read_text().splitlines():
            digest, name = line.split()
            if hashlib.sha256((checkout / name).read_bytes()).hexdigest() != digest:
                raise ValueError(f"Different RTL revision for {name}")
    with net.open() as stream:
        cut = extract(json.load(stream)["modules"][TOP])
    out.mkdir(parents=True, exist_ok=True)
    (out / "cut.json").write_text(json.dumps({"modules": {"mio_cut": cut}}))
    width = len(cut["ports"]["other"]["bits"])
    (out / "prove.ys").write_text(
        "read_json cut.json\n"
        f'read_verilog -sv -DOTHER_WIDTH={width} "{HERE / "miter.sv"}"\n'
        "prep -top check_outputs -flatten\ncheck -assert\n"
        "sat -verify -prove ok 1 -set-def-inputs -show-inputs\n"
        "sat -falsify -set-def-inputs -set sel[6:0] 41 -set csb 1 -prove oe[0] 1 "
        "-show oe[0] -show csb -show sel[6:0] -dump_json polarity.json\n"
    )
    with (out / "prove.log").open("w") as log:
        subprocess.run(
            [yosys, "-Q", "-s", "prove.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=120,
        )
    if not (out / "polarity.json").is_file():
        raise ValueError("Missing SPI polarity counterexample")
    print(
        f"Verified 47 MIO selectors, 94 endpoints and SPI control. See {out / 'prove.log'}"
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--net", type=Path, required=True, help="Pinned flattened Yosys-Slang netlist"
    )
    parser.add_argument(
        "--checkout", type=Path, help="Also check hashes in a local OpenTitan tree"
    )
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--yosys", default="yosys")
    args = parser.parse_args()
    run(
        args.net,
        args.output,
        str(Path(args.yosys).resolve()) if "/" in args.yosys else args.yosys,
        args.checkout,
    )
