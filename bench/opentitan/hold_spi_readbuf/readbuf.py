"""Prove SPI read-buffer index retention independently of the SRAM request."""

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
READ = SPI + "u_readcmd."


def extract(top):
    drivers = index(top)

    def bits(path):
        return top["netnames"][path]["bits"]

    def root(bit):
        seen = set()
        while drivers.get(bit) and drivers[bit][1]["type"] == "$buf":
            if bit in seen:
                raise ValueError("Cyclic clock alias")
            seen.add(bit)
            _, cell, lane = drivers[bit]
            bit = cell["connections"]["A"][lane]
        return bit

    inputs = {
        "state": [],
        "csb": bits("dio_in_i")[12:13],
        "scan": bits("scanmode_i"),
        "scan_rst": bits("scan_rst_ni"),
        "rst": bits(SPI + "rst_ni"),
    }
    for name in ("sel_dp_i", "opcode_i", "s2p_bitcnt_i", "s2p_valid_i", "s2p_byte_i",
                 "addr_4b_en_i", "bitcnt", "dummycnt"):
        inputs[name] = bits(READ + name)
    outputs = {"d": [], "ad": [], "release_n": [], "flip": bits(READ + "readbuf_flip")}
    rows = []
    for name, width, reset in (
        ("readbuf_idx", 1, "rst_ni"),
        ("main_st", 4, "rst_spi_n"),
        ("addr_q", 32, "rst_spi_n"),
    ):
        word = bits(READ + name)
        cell = drivers[word[0]][1]
        pins = cell["connections"]
        if not (
            cell["type"] == "$aldff"
            and len(word) == width
            and pins["Q"] == word
            and pins["AD"] == ["0"] * width
            and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
            and int(cell["parameters"]["CLK_POLARITY"], 2)
            and root(pins["CLK"][0]) == root(bits(SPI + "clk_spi_in_buf")[0])
            and root(pins["ALOAD"][0]) == root(bits(SPI + reset)[0])
        ):
            raise ValueError(f"Unexpected flop bank {name}")
        rows.append((TOP + "." + READ + name, len(inputs["state"]), width, SPI + reset))
        inputs["state"].extend(word)
        outputs["release_n"].extend(pins["ALOAD"] * width)
        outputs["d"].extend(pins["D"])
        outputs["ad"].extend(pins["AD"])
    cut = [bit for group in inputs.values() for bit in group]
    if len(set(cut)) != len(cut) or not all(isinstance(bit, int) for bit in cut):
        raise ValueError("Aliased read-command inputs")
    # Check the exact register support of the index D pin independently of svlens.
    _, support = cone(drivers, set(), outputs["d"][:1], None)
    if support != set(inputs["state"][:15]):
        raise ValueError("Index must depend only on itself, main_st and addr_q[9:0]")
    cells, other = cone(drivers, set(cut), [b for group in outputs.values() for b in group], None)
    if other:
        raise ValueError(f"Missing read-command state: {other}")
    return module(cells, inputs, outputs), rows


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    for name in ("banks.csv", "selected.vcd"):
        (out / name).unlink(missing_ok=True)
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
        dut, rows = extract(json.loads(net.read_bytes())["modules"][TOP])
    (out / "bank.json").write_text(json.dumps({"modules": {"bank": dut}}))
    (out / "readbuf.sv").write_bytes((HERE / "readbuf.sv").read_bytes())
    for name in ("prove", "history"):
        yosys(out, name, (HERE / f"{name}.ys").read_text())
    if not (out / "selected.vcd").is_file():
        raise ValueError("Missing index change witness")
    with (out / "banks.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("bank", "lsb", "width", "reset"))
        writer.writerows(rows)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--output", type=Path, required=True)
    cli.add_argument("--net", type=Path, help="Trusted, flattened Slang JSON for the pinned top")
    args = cli.parse_args()
    run(args.output, args.net)
