"""Check the labeled register connections in the synthesized netlist."""

import argparse
import csv
import json
import subprocess
import tempfile
from pathlib import Path


HERE = Path(__file__).resolve().parent


def check(rtl, drivers, mode=None, stages=None, *, slang=False):
    options = f"-set STAGES {stages}" if stages else ""
    params = f"chparam -set MODE {mode} {options} top; " if mode is not None else ""
    read = (f"read_slang --top top -G MODE={mode} -G STAGES={stages} {rtl}; " if slang
            else f"read_verilog -sv {rtl}; {params}")
    with tempfile.TemporaryDirectory() as tmp:
        cmd = read + f'prep -flatten -top top; write_json "{tmp}/net.json"'
        subprocess.run(["yosys", "-q", "-p", cmd], cwd=HERE, check=True, timeout=20)
        top = json.loads(Path(tmp, "net.json").read_text())["modules"]["top"]

    def bit(name):
        value, = top["netnames"][name]["bits"]
        return value

    flops = {}
    for cell in top["cells"].values():
        assert cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2)
        ports = cell["connections"]
        q, = ports["Q"]
        flops[q] = (ports["CLK"][0], ports["D"][0])
    for target, driver in drivers.items():
        if driver in ("src", "side"):
            clk, data = ("clk_a", "d") if driver == "src" else ("clk_b", "local_d")
            assert flops[bit(driver)] == (bit(clk), bit(data)), (rtl, mode, stages, driver)
        expected = driver if driver in ("0", "1") else bit(driver)
        assert flops[bit(target)] == (bit("clk_b"), expected), (rtl, mode, stages, target)
    if stages == 1:
        assert bit("q") == bit("first")
    elif stages == 2:
        assert flops[bit("q")] == (bit("clk_b"), bit("first"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--read-slang", action="store_true", help="also synthesize named task arguments")
    args = parser.parse_args()
    variants = [("lanes", "labels"), ("nested", "nested"), ("output", "output")]
    if args.read_slang:
        variants.append(("named", "named"))
    total = 0
    for rtl, labels in variants:
        with (HERE / f"{labels}.csv").open() as file:
            for row in csv.DictReader(file):
                for stages in (1, 2):
                    check(f"{rtl}.sv", {"first": row["driver"]}, int(row["mode"]), stages, slang=rtl == "named")
                    total += 1
    with (HERE / "locals.csv").open() as file:
        locals_rows = list(csv.DictReader(file))
    for row in locals_rows:
        check("locals.sv", {"first": row["first"], "raw": row["raw"], "q": "first"}, int(row["mode"]))
    with (HERE / "masks.csv").open() as file:
        check("masks.sv", {row["target"]: row["driver"] for row in csv.DictReader(file)})
    print(f"Verified {total + len(locals_rows) + 1} task variants with Yosys.")
