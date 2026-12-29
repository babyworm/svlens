"""Trace each generated scalar receiver back to its post-proc Yosys pins."""

import json
import subprocess
from pathlib import Path


def check_pins(case, tmp):
    Path(tmp, "top.sv").write_text(case.rtl)
    cmd = "read_verilog -sv top.sv; hierarchy -check -top top; proc; check -assert; write_json pins.json"
    subprocess.run(["yosys", "-q", "-p", cmd], cwd=tmp, check=True, timeout=20)
    top = json.loads(Path(tmp, "pins.json").read_text())["modules"]["top"]

    def bit(name):
        (value,) = top["netnames"][name]["bits"]
        return value

    ffs, gates = {}, {}
    for cell in top["cells"].values():
        pins = cell["connections"]
        if cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2):
            ffs[tuple(pins["Q"])] = pins
        elif cell["type"] in ("$mux", "$xor"):
            (out,) = pins["Y"]
            gates[out] = [(src, key == "S") for key, (src,) in pins.items() if key != "Y"]
        else:
            raise ValueError(f"{case.name}: unexpected cell {cell['type']}")

    launches = {}
    for source in ("p", "t"):
        launch = ffs[(bit(source),)]
        if launch["D"] != [bit(source + "_i")] or launch["CLK"] != [bit("src_clk")]:
            raise ValueError(f"{case.name}: unexpected source wiring for {source}")
        launches[bit(source)] = source

    for dest, labels in case.pin_roles.items():
        receiver = ffs[(bit(dest),)]
        if receiver["CLK"] != [bit("dst_clk")]:
            raise ValueError(f"{case.name}: unexpected clock for {dest}")
        # A signal can reach a mux through both its select and data pins.
        stack = [(receiver["D"][0], False)]
        seen = set()
        roles = {"p": set(), "t": set()}
        while stack:
            value, control = stack.pop()
            if (value, control) in seen or value in ("0", "1"):
                continue
            seen.add((value, control))
            if value in launches:
                roles[launches[value]].add("control" if control else "data")
            elif value in gates:
                stack.extend((src, control or select) for src, select in gates[value])
            else:
                raise ValueError(f"{case.name}: unexpected driver for {dest} at {value}")
        for source, kinds in roles.items():
            role = "both" if len(kinds) == 2 else next(iter(kinds), "absent")
            if role != labels[source]:
                raise ValueError(
                    f"{case.name} {source}->{dest}: expected pin role {labels[source]}, got {role}"
                )
