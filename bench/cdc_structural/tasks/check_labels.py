"""Check the labeled register connections in the synthesized netlist."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path


HERE = Path(__file__).resolve().parent


def check(rtl, drivers, mode=None, stages=None):
    options = f"-set STAGES {stages}" if stages else ""
    params = f"chparam -set MODE {mode} {options} top; " if mode is not None else ""
    with tempfile.TemporaryDirectory() as tmp:
        cmd = (f"read_verilog -sv {rtl}; {params}"
               f'prep -flatten -top top; write_json "{tmp}/net.json"')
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
    with (HERE / "labels.csv").open() as file:
        rows = list(csv.DictReader(file))
    for row in rows:
        for stages in (1, 2):
            check("lanes.sv", {"first": row["driver"]}, int(row["mode"]), stages)
    with (HERE / "locals.csv").open() as file:
        locals_rows = list(csv.DictReader(file))
    for row in locals_rows:
        check("locals.sv", {"first": row["first"], "raw": row["raw"], "q": "first"}, int(row["mode"]))
    with (HERE / "masks.csv").open() as file:
        check("masks.sv", {row["target"]: row["driver"] for row in csv.DictReader(file)})
    print(f"Verified {2 * len(rows) + len(locals_rows) + 1} task variants with Yosys.")
