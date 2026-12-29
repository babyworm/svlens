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


def check(mode, nibbles):
    script = f"read_slang --top top -G MODE={mode} loops.sv; proc; flatten; opt; write_json out.json"
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "loops.sv").write_bytes((HERE / "loops.sv").read_bytes())
        subprocess.run(["yosys", "-m", "slang", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
        net = json.loads(Path(tmp, "out.json").read_text())["modules"]["top"]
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
    print("Verified 72 output bits across nine fixed-array loops.")
