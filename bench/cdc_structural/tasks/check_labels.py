"""Check the labeled register connections in the synthesized netlist."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path


HERE = Path(__file__).resolve().parent


def check(mode, stages, driver):
    with tempfile.TemporaryDirectory() as tmp:
        cmd = (f"read_verilog -sv lanes.sv; chparam -set MODE {mode} -set STAGES {stages} top; "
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
    clk, data = ("clk_a", "d") if driver == "src" else ("clk_b", "local_d")
    assert flops[bit(driver)] == (bit(clk), bit(data)), (mode, stages)
    assert flops[bit("first")] == (bit("clk_b"), bit(driver)), (mode, stages)
    if stages == 1:
        assert bit("q") == bit("first")
    else:
        assert flops[bit("q")] == (bit("clk_b"), bit("first"))


if __name__ == "__main__":
    with (HERE / "labels.csv").open() as file:
        rows = list(csv.DictReader(file))
    for row in rows:
        for stages in (1, 2):
            check(int(row["mode"]), stages, row["driver"])
    print(f"Verified {2 * len(rows)} task connections with Yosys.")
