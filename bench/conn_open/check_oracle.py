"""Check every fixture output against unflattened Yosys connectivity."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def verify(binary):
    root = Path(__file__).resolve().parent
    labels = json.loads((root / "labels.json").read_text())
    lines = (root / "pins.sv").read_text().splitlines()
    for name, (line, column) in labels["declarations"].items():
        assert lines[line - 1][column - 1:].startswith(name)
    for top, case in labels["tops"].items():
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "netlist.json"
            script = f'read_verilog -sv pins.sv; hierarchy -top {top}; write_json "{output}"'
            subprocess.run([binary, "-q", "-p", script], cwd=root, check=True, timeout=30)
            modules = json.loads(output.read_text())["modules"]
        pins = {
            f"{instance}.{name}": bool(cell["connections"].get(name))
            for instance, cell in modules[top]["cells"].items()
            for name, port in modules[cell["type"]]["ports"].items()
            if port["direction"] == "output"
        }
        assert {p for p in pins if pins[p]} == set(case["connected"])
        assert {p for p in pins if not pins[p]} == case["open"].keys()
        for pin, site in case["open"].items():
            instance, name = pin.split(".")
            if site is None:
                # Token pasting has no single source spelling for "busy".
                assert pin == "u_pasted.busy" and "`JOIN_PIN(bu)" in lines[63]
                continue
            line = lines[site["line"] - 1]
            offset = site["column"] - 1
            if site["kind"] == "explicit_open":
                assert (line[offset - 1:].replace(" ", "").startswith(f".{name}()")
                        or (line[:offset].endswith("`OPEN_ARG(") and line[offset:].startswith(name + ")")))
            elif site["kind"] == "omitted":
                assert (line[offset:].startswith(instance + "(")
                        or (line[:offset].endswith("`OMIT_PINS(") and line[offset:].startswith(instance + ")")))
            else:
                assert site["kind"] == "empty_positional"
                assert line[offset] in ",)" and line[:offset].rstrip().endswith(("(", ","))
        print(f'{top}: {len(case["open"])} open and {len(case["connected"])} connected outputs')


if __name__ == "__main__":
    verify(sys.argv[1] if len(sys.argv) > 1 else "yosys")
