"""Derive first-stage reaches and taps from the unoptimized D/Q pins in Yosys."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def designs():
    template = (HERE / "wide.sv").read_text()
    with (HERE / "wide.csv").open() as file:
        cases = list(csv.DictReader(file))
    for case in cases:
        for rows in (63, 64, 65):
            text = template.replace("Rows = 64", f"Rows = {rows}")
            for param in ("Shared", "CopyHigh", "Debug"):
                text = text.replace(f"{param} = 1", f"{param} = {case[param]}")
            yield case["id"] + "_" + str(rows), text, {key: case[key] for key in ("payload_q", "tag_q")}


def read_pins(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Preserve unused lanes. The policy asks whether each launch reached a second FF.
        script = "read_verilog -sv top.sv; hierarchy -top top; proc; write_json flat.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
        net = json.loads(Path(tmp, "flat.json").read_text())["modules"]["top"]
    wires = {name: sig["bits"] for name, sig in net["netnames"].items()}
    flops = {tuple(c["connections"]["Q"]): c["connections"] for c in net["cells"].values() if c["type"] == "$dff"}

    return wires, flops, net["cells"]


def check(rtl, labels):
    wires, flops, _ = read_pins(rtl)

    def d(name, clock):
        ff = flops[tuple(wires[name])]
        assert ff["CLK"] == wires[clock]
        return ff["D"]

    first = wires["first_q"]
    inputs = d("first_q", "dst_clk")
    second, = d("q", "dst_clk")
    debug, = wires["debug_o"]
    assert second in first and (debug == "0" or debug in first)
    for name, expected in labels.items():
        d(name, "src_clk")
        source, = wires[name]
        captured = {bit for bit, value in zip(first, inputs, strict=True) if value == source}
        actual = ("absent" if not captured else "raw" if second not in captured else
                  "tap" if debug in captured else "copy")
        assert actual == expected, (name, actual, expected)


if __name__ == "__main__":
    total = 0
    for _, design, expected in designs():
        check(design, expected)
        total += len(expected)
    print(f"Verified {total} launch/first pairs at three width boundaries.")
