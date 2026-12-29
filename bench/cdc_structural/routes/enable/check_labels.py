"""Check second-stage data, enable and reset pins independently with Yosys."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def designs():
    template = (HERE / "top.sv").read_text()
    target = "@(posedge dst_clk) begin\n        if (en) q <= first;"
    if template.count(target) != 1:
        raise ValueError("Expected exactly one second-stage template")
    with (HERE / "labels.csv").open(newline="") as file:
        cases = list(csv.DictReader(file))
    for row in cases:
        for mode in ("none", "sync", "async"):
            event = "posedge dst_clk" + (" or negedge rst_n" if mode == "async" else "")
            body = row["statement"]
            if mode != "none":
                # Keep all writes, including a default NBA, below the reset priority.
                body = f"if (!rst_n) q <= 1'b0;\n        else begin\n            {body}\n        end"
            rtl = template.replace(target, f"@({event}) begin\n        {body}")
            yield row["id"] + "_" + mode, rtl, row["role"]


def classify(rtl, mode):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        script = "read_verilog -sv top.sv; hierarchy -check -top top; proc; opt; write_json net.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
        net = json.loads(Path(tmp, "net.json").read_text())["modules"]["top"]

    wires = {name: sig["bits"] for name, sig in net["netnames"].items()}
    cells = net["cells"].values()

    def driver(pin, bits):
        cell, = (c for c in cells if c["connections"].get(pin) == bits)
        return cell

    def flop(name, clock):
        ff = driver("Q", wires[name])
        if ff["connections"]["CLK"] != wires[clock] or int(ff["parameters"]["CLK_POLARITY"], 2) != 1:
            raise ValueError(f"Wrong clock on {name}")
        return ff

    for name, source in (("src", "data_i"), ("first", "src"), ("en", "enable_i"), ("side", "side_i")):
        if name in ("en", "side") and name not in wires:
            continue  # The control cases may drop an unused local register.
        ff = flop(name, "src_clk" if name == "src" else "dst_clk")
        if ff["type"] != "$dff" or ff["connections"]["D"] != wires[source]:
            raise ValueError(f"Unexpected driver for {name}")

    q = flop("q", "dst_clk")
    pins, params = q["connections"], q["parameters"]
    prefix = {"none": "", "sync": "s", "async": "a"}[mode]
    if q["type"] != f"${prefix}dff" + ("e" if "EN" in pins else ""):
        raise ValueError(f"Unexpected second-stage cell {q['type']}")
    if prefix:
        reset = prefix.upper() + "RST"
        if (pins[reset] != wires["rst_n"] or int(params[reset + "_POLARITY"], 2)
                or int(params[reset + "_VALUE"], 2)):
            raise ValueError("Expected active-low reset to zero")

    first = wires["first"]
    if "EN" not in pins:
        mux = driver("Y", pins["D"])
        if mux["type"] == "$mux" and mux["connections"] == {
            "A": wires["side"], "B": first, "S": wires["en"], "Y": pins["D"]
        }:
            return "mixed"
    elif int(params["EN_POLARITY"], 2) == 1:
        if pins["EN"] == first and pins["D"] == wires.get("side"):
            return "control"
        if pins["D"] == first:
            if pins["EN"] == wires["enable_i"]:
                return "external"
            if pins["EN"] == wires.get("en"):
                readers = [(cell, pin) for cell in cells for pin, bits in cell["connections"].items()
                           if cell["port_directions"][pin] == "input" and first[0] in bits]
                if readers == [(q, "D")]:
                    return "copy"
            else:
                gate = driver("Y", pins["EN"])
                inputs = gate["connections"]
                if gate["type"] == "$xor" and [inputs["A"], inputs["B"]] in (
                    [first, wires["en"]], [wires["en"], first]
                ):
                    return "control"
    raise ValueError("Unknown second-stage wiring")


if __name__ == "__main__":
    seen = set()
    for name, design, expected in designs():
        actual = classify(design, name.rsplit("_", 1)[1])
        if name in seen or actual != expected:
            raise ValueError((name, actual, expected))
        seen.add(name)
    if len(seen) != 30:
        raise ValueError(f"Expected 30 cases, got {len(seen)}")
    print(f"Verified {len(seen)} enabled second-stage cases with Yosys.")
