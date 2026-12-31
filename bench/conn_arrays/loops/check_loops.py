"""Check all eight output bits against a separately flattened Yosys netlist."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def designs():
    with (HERE / "labels.csv").open() as file:
        labels = list(csv.DictReader(file))
    if [int(row["mode"]) for row in labels] != list(range(9)):
        raise ValueError("Expected nine loop modes")
    for row in labels:
        yield row["mode"], row["name"], (row["low_nibble"], row["high_nibble"])


def flatten(filename, options=""):
    script = f"read_slang --top top {options} {filename}; proc; flatten; opt; write_json out.json"
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, filename).write_bytes((HERE / filename).read_bytes())
        subprocess.run(["yosys", "-m", "slang", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
        return json.loads(Path(tmp, "out.json").read_text())["modules"]["top"]


def check_selectors():
    net = flatten("selectors.sv")
    controls = {}
    for cell in net["cells"].values():
        if cell["type"] != "$mux":
            raise ValueError(f"Unexpected gate {cell['type']}")
        pins = cell["connections"]
        control, = pins["S"]
        for bit in pins["Y"]:
            if bit in controls:
                raise ValueError("Multiple drivers")
            controls[bit] = control
    s0, s1 = net["ports"]["c"]["bits"]
    observed = [controls[y] for y in net["ports"]["q"]["bits"]]
    if observed != [s0, s0, s1, s1, s1, s1, s0, s0]:
        raise ValueError(observed)


def check(mode, nibbles):
    net = flatten("loops.sv", f"-G MODE={mode}")
    wires = {key: port["bits"] for key, port in net["ports"].items()}
    choices = {}
    for cell in net["cells"].values():
        if cell["type"] != "$mux":
            raise ValueError(f"Unexpected gate {cell['type']}")
        pins = cell["connections"]
        if pins["S"] != wires["sel"]:
            raise ValueError("Wrong selector")
        for bit, high, low in zip(pins["Y"], pins["B"], pins["A"], strict=True):
            choices[bit] = [high] if high == low else [high, low]
    for i, bit in enumerate(wires["q"]):
        label = nibbles[i // 4]
        expected = ["x"] if label == "x" else [
            wires[source][4 * int(word) + i % 4] for source, word in label.split("|")
        ]
        found = choices.get(bit, [bit])
        if found != expected:
            raise ValueError((mode, i, found, expected))


if __name__ == "__main__":
    for mode, name, nibbles in designs():
        check(mode, nibbles)
    check_selectors()
    print("Verified 72 output bits across nine fixed-array loops and 8 mux control pins.")
