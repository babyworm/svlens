"""Check the SPI firmware pointers from reset on the pinned Earlgrey graph."""

import argparse
import csv
import hashlib
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

SPI = "u_spi_device."
FW = "u_fwmode."
# The first six fields are also observed individually by the miter.
BANKS = [
    FW + "u_rxf_ctrl.wptr",
    FW + "u_txf_ctrl.rptr",
    FW + "u_rxf_ctrl.st",
    FW + "u_txf_ctrl.st",
    "u_reg.u_txf_ptr_wptr.q",
    "u_s2p.cnt",
    FW + "u_rxf_ctrl.pos",
    FW + "u_rxf_ctrl.byte_enable",
    FW + "u_rxf_ctrl.cur_timer",
    FW + "u_txf_ctrl.pos",
    FW + "u_txf_ctrl.wptr_q",
    "u_reg.u_control_mode.q",
    "u_reg.u_control_rst_rxfifo.q",
    "u_reg.u_control_rst_txfifo.q",
    "io_mode_outclk",
]
for fifo in ("u_rx_fifo.", "u_tx_fifo."):
    BANKS.extend(
        FW + fifo + reg
        for reg in (
            "fifo_wptr_q",
            "fifo_wptr_gray_q",
            "fifo_rptr_q",
            "fifo_rptr_gray_q",
            "fifo_rptr_sync_q",
            "sync_rptr.u_sync_1.q_o",
            "sync_rptr.u_sync_2.q_o",
            "sync_wptr.u_sync_1.q_o",
            "sync_wptr.u_sync_2.q_o",
        )
    )


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def sig(name):
        return bits(SPI + name)

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Loop in clock or reset aliases")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    inputs = {
        "csb": bits("dio_in_i")[12:13],
        "scan": bits("scanmode_i"),
        "scan_rst": bits("scan_rst_ni"),
        "rst": sig("rst_ni"),
        "state": [],
        "ready": sig(FW + "u_tx_fifo.rready_i"),
    }
    for name in ("reg_we", "reg_addr", "reg_wdata", "reg_error"):
        inputs[name] = sig("u_reg." + name)
    for side in ("rx", "tx"):
        for signal in ("sram_gnt", "sram_rvalid"):
            inputs[side + "_" + signal] = sig(FW + "u_" + side + "f_ctrl." + signal)
    outputs = {
        "release_n": [],
        "d": [],
        "ad": [],
        "pin": sig("cio_csb_i"),
        "rx_valid": sig(FW + "u_rx_fifo.wvalid_i"),
        "rx_empty": sig(FW + "u_rx_fifo.empty_rclk"),
        "tx_empty": sig(FW + "u_txf_ctrl.sramf_empty"),
    }
    for name in ("rst_spi_n", "rst_txfifo_n", "rst_rxfifo_n", "sram_rst_n"):
        outputs[name] = sig(name)
    clocks = {root(sig(k)[0]): k for k in ("clk_i", "sram_clk", "clk_spi_in_buf", "clk_spi_out_buf")}
    resets = {
        root(sig(k)[0]): k
        for k in ("rst_ni", "rst_spi_n", "rst_txfifo_n", "rst_rxfifo_n", "sram_rst_n")
    }
    rows = []
    for name in BANKS:
        word = sig(name)
        cell = drivers[word[0]][1]
        pins = cell["connections"]
        if not (
            cell["type"] == "$aldff"
            and pins["Q"] == word
            and set(pins["AD"]) <= {"0", "1"}
            and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
            and int(cell["parameters"]["CLK_POLARITY"], 2)
        ):
            raise ValueError(f"Unexpected FF {name}")
        rows.append(
            (
                TOP + "." + SPI + name,
                len(inputs["state"]),
                len(word),
                clocks[root(pins["CLK"][0])],
                resets[root(pins["ALOAD"][0])],
                "".join(reversed(pins["AD"])),
            )
        )
        inputs["state"].extend(word)
        outputs["release_n"].extend(pins["ALOAD"] * len(word))
        outputs["d"].extend(pins["D"])
        outputs["ad"].extend(pins["AD"])

    cut = [b for word in inputs.values() for b in word]
    if len(set(cut)) != len(cut) or not all(isinstance(b, int) for b in cut):
        raise ValueError("Aliased input at the graph cut")
    cells, other = cone(drivers, set(cut), [b for word in outputs.values() for b in word], None)
    inputs["aux"] = sorted(other)
    if len(other) != 80 or len(inputs["state"]) != 158:
        raise ValueError("Unexpected state width")
    # Unrelated state stays free in the induction proof. The two concrete
    # transaction histories use these registers' actual async-load values.
    aux = "".join(drivers[b][1]["connections"]["AD"][drivers[b][2]] for b in reversed(inputs["aux"]))
    if set(aux) - {"0", "1"}:
        raise ValueError("Nonconstant auxiliary reset data")
    return module(cells, inputs, outputs), rows, aux


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    (out / "banks.csv").unlink(missing_ok=True)
    files = FILELIST.read_text().splitlines()
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, name = line.split()
        path = HERE.parent / name
        if str(path) not in files or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Missing or changed pinned RTL: {name}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        if net is None:
            work = Path(tmp)
            (work / "earlgrey.f").write_text(FILELIST.read_text())
            yosys(
                work,
                "elab",
                f"read_slang --top {TOP} --single-unit --ignore-assertions -F earlgrey.f\n"
                "flatten\nwrite_json -noscopeinfo net.json\n",
            )
            net = work / "net.json"
        dut, rows, aux = extract(json.loads(net.read_bytes())["modules"][TOP])
    (out / "bank.json").write_text(json.dumps({"modules": {"bank": dut}}))
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    for name in ("warm", "write", "selected", "scan"):
        (out / f"{name}.json").unlink(missing_ok=True)
    yosys(out, "prove", (HERE / "prove.ys").read_text())
    log = (out / "prove.log").read_text()
    if (
        log.count("SAT proof finished - no model found: SUCCESS!") != 2
        or log.count("SAT solving finished - model found:") != 4
    ):
        raise ValueError("Missing proof or control")
    (out / "history.sv").write_bytes((HERE / "history.sv").read_bytes())
    for name in ("rx", "tx"):
        (out / f"{name}.vcd").unlink(missing_ok=True)
    yosys(out, "history", (HERE / "history.ys.in").read_text().replace("@AUX@", aux))
    if not all((out / f"{name}.vcd").is_file() for name in ("rx", "tx")):
        raise ValueError("Missing SPI transaction witness")
    with (out / "banks.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("bank", "lsb", "width", "clock", "reset", "initial"))
        writer.writerows(rows)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted flattened Slang JSON for this checkout")
    args = cli.parse_args()
    run(args.output, args.net)
