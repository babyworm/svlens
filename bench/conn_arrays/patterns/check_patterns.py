"""Check all array-pattern labels against Yosys wire identities after Slang elaboration."""

import argparse
import csv
import json
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
SOURCES = ("top.ta.q", "top.tb.q")
DESTS = ("top.sinks.l.i", "top.sinks.r.i")


def labels():
    with (HERE / "labels.csv").open(newline="") as stream:
        rows = list(csv.reader(stream))[1:]
    if [int(row[0]) for row in rows] != list(range(15)):
        raise ValueError("Expected fifteen configurations")
    legal = {"0", "1"} | {f"{pin}{i}" for pin in "ab" for i in range(12)}
    for mode, name, left, right in rows:
        words = left.split(), right.split()
        if any(len(word) != 8 or set(word) - legal for word in words):
            raise ValueError(f"Malformed label for {name}")
        yield mode, name, words


def cases():
    """Yield mode string, name and all source, bit, destination, bit tuples."""
    for mode, name, words in labels():
        mappings = [
            (SOURCES["ab".index(token[0])], int(token[1:]), dest, offset)
            for dest, word in zip(DESTS, words, strict=True)
            for offset, token in enumerate(word)
            if token not in ("0", "1")
        ]
        yield mode, name, mappings


def roots(module, *, allow_logic=False):
    # Preserve named port boundaries and follow only identity buffers.
    wires = {}
    for cell in module["cells"].values():
        if cell["type"] != "$buf":
            if allow_logic:
                continue
            raise ValueError(f"Unexpected cell {cell['type']}")
        connections = cell["connections"]
        for dst, src in zip(connections["Y"], connections["A"], strict=True):
            if dst in wires:
                raise ValueError("Multiple drivers")
            wires[dst] = src

    def root(bit):
        visited = set()
        while bit in wires:
            if bit in visited:
                raise ValueError("Circular buffer path")
            visited.add(bit)
            bit = wires[bit]
        return bit

    return {key: [root(bit) for bit in net["bits"]] for key, net in module["netnames"].items()}


def check(yosys, mode, rtl):
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        (tmp / "patterns.sv").write_text(rtl)
        script = f"read_slang --top top -G MODE={mode} patterns.sv; flatten; proc; write_json out.json"
        subprocess.run([yosys, "-q", "-m", "slang", "-p", script], check=True, cwd=tmp, timeout=30)
        net = roots(json.loads((tmp / "out.json").read_text())["modules"]["top"])
    origin = {"0": "0", "1": "1"}
    for source, pin in zip(SOURCES, "ab", strict=True):
        if net[source.removeprefix("top.")] != net[pin]:
            raise ValueError(f"Unexpected producer mapping for {source}")
        origin.update({bit: f"{pin}{i}" for i, bit in enumerate(net[pin])})
    if len(origin) != 26:
        raise ValueError("Expected 24 independent source bits")
    words = []
    for dest, pin in zip(DESTS, ("left", "right"), strict=True):
        if net[dest.removeprefix("top.")] != net[pin]:
            raise ValueError(f"Unexpected receiver mapping for {dest}")
        words.append([origin[bit] for bit in net[pin]])
    return tuple(words)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("yosys", nargs="?", default="yosys")
    args = parser.parse_args()
    tool = shutil.which(args.yosys)
    if not tool:
        raise SystemExit("Yosys executable not found")
    tool = Path(tool).absolute()
    rtl = (HERE / "patterns.sv").read_text()
    mutations = {
        "positional": ("x[0][3:0], x[1][3:0]", "x[1][3:0], x[0][3:0]"),
        "override_key": ("default:y[1][3:0]", "default:y[0][3:0]"),
        "rows": ("rx l(grid[4], left)", "rx l(grid[5], left)"),
        "port_slices": ("words[4:5], left", "words[6:7], left"),
    }
    for mode, name, expected in labels():
        actual = check(tool, mode, rtl)
        if actual != expected:
            raise ValueError((name, actual, expected))
        if name in mutations:
            old, new = mutations[name]
            if check(tool, mode, rtl.replace(old, new)) == expected:
                raise ValueError(f"Mutation escaped in {name}")
    print("Verified 240 output bits in 15 configurations and rejected four wiring mutations")
