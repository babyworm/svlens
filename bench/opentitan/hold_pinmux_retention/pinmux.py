"""Extract the actual Earlgrey pinmux FF inputs and low-power connection."""

import argparse
import csv
import hashlib
import itertools
import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.opentitan.hold_flash.flash import FILELIST, TOP, cone, index, module, yosys

PIN = "u_pinmux_aon."


def extract(top):
    drivers = index(top)

    def bits(name):
        return top["netnames"][name]["bits"]

    def bank(name, width):
        q = bits(PIN + name)
        cell = drivers[q[0]][1]
        pins = cell["connections"]
        if not (
            cell["type"] == "$aldff"
            and pins["Q"] == q
            and pins["AD"] == ["0"] * width
            and int(cell["parameters"]["CLK_POLARITY"], 2)
            and not int(cell["parameters"]["ALOAD_POLARITY"], 2)
            and pins["CLK"] == bits(PIN + "clk_i")
            and pins["ALOAD"] == bits(PIN + "rst_ni")
        ):
            raise ValueError(f"Unexpected FF bank {name}")
        return pins

    path = (
        "u_pwrmgr_aon.i_fsm.low_power_o",
        "u_pwrmgr_aon.low_power_o",
        "pwrmgr_aon_low_power",
        PIN + "sleep_en_i",
    )
    for source, dest in itertools.pairwise(path):
        (bit,) = bits(dest)
        _, cell, lane = drivers[bit]
        if cell["type"] != "$buf" or [cell["connections"]["A"][lane]] != bits(source):
            raise ValueError(f"Unexpected low-power alias {dest}")

    sleep = bank("sleep_en_q", 1)
    inputs = {
        "low_power": bits("pwrmgr_aon_low_power"),
        "previous_sleep": sleep["Q"],
        "prior": [],
        "live": [],
        "enable": [],
        "mode": [],
    }
    outputs = {"d": [], "ad": [], "sleep_d": sleep["D"]}
    rows = []
    for pad, width in (("mio", 47), ("dio", 24)):
        for k in range(width):
            for field, register in (("enable", "en"), ("mode", "mode")):
                inputs[field].extend(bits(PIN + f"u_reg.u_{pad}_pad_sleep_{register}_{k}.q"))
        for kind in ("out", "oe"):
            name = f"{pad}_{kind}_retreg_q"
            pins = bank(name, width)
            rows.append((TOP + "." + PIN + name, len(inputs["prior"]), width, "held"))
            inputs["prior"].extend(pins["Q"])
            inputs["live"].extend(bits(PIN + f"{pad}_{kind}"))
            outputs["d"].extend(pins["D"])
            outputs["ad"].extend(pins["AD"])
    cut = [b for word in inputs.values() for b in word]
    if len(cut) != len(set(cut)) or len(cut) != 2 + 3 * 142 + 71:
        raise ValueError("Aliased or missing bank inputs")
    cells, other = cone(drivers, set(cut), outputs["d"] + outputs["sleep_d"], None)
    if other:
        raise ValueError("Unmodelled registers in retention cone")
    return module(cells, inputs, outputs), rows


def run(out, net=None):
    out.mkdir(parents=True, exist_ok=True)
    for name in ("observed.csv", "reentry.json"):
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
    (out / "miter.sv").write_bytes((HERE / "miter.sv").read_bytes())
    yosys(
        out,
        "prove",
        """read_json bank.json
read_verilog -sv miter.sv
hierarchy -check -top miter
flatten
opt -full
check -assert
sat -set-def-inputs -set rst_n 1 -set low_power 0 -verify -prove changed 0 -prove sleep_d 0
sat -set-def-inputs -set rst_n 1 -set previous_sleep 1 -set low_power 1 -verify -prove changed 0
sat -set-def-inputs -set rst_n 1 -set previous_sleep 1 -set low_power 0 -set prior -1 -set enable -1 -set high_z 1 -prove all_changed 0 -falsify -show-inputs -show-outputs -dump_json reentry.json
""",
    )
    if not (out / "reentry.json").is_file():
        raise ValueError("Missing re-entry witness")
    with (out / "observed.csv").open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(("dest", "lsb", "width", "active"))
        writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--net", type=Path, help="Trusted, flattened Slang JSON for the pinned top")
    args = parser.parse_args()
    run(args.output, args.net)
