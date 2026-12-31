"""Verify masked parity and explicit selections against independent bit labels."""

import csv
import json
import subprocess
import tempfile
from functools import cache
from itertools import chain
from pathlib import Path

HERE = Path(__file__).resolve().parent
EXTRA = "lane[31].extra.src"
HALVES = ("00000000FFFFFFFF", "FFFFFFFF00000000")
MASKS = {
    "below": HALVES,
    "halves": HALVES,
    "stripes": ("5555555555555555", "AAAAAAAAAAAAAAAA"),
    "gap": ("000000007FFFFFFF", "FFFFFFFE00000000"),
    "overlap": ("00000000FFFFFFFF", "FFFFFFFF80000000"),
}


def cases():
    """Yield name, RTL and FF name -> tuple of (source bit, destination bit)."""
    base = (HERE / "parity.sv").read_text()
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if [row["name"] for row in rows] != list(MASKS):
        raise ValueError("Missing or duplicated parity case")
    for row in rows:
        name, words, extra = row["name"], int(row["words"]), int(row["extra"])
        labels = []
        for dest in range(2):
            offsets = range(*(int(row[f"q{dest}_{key}"]) for key in ("start", "stop", "step")))
            labels.extend((bit, dest) for bit in offsets)
        routes = tuple(sorted(labels))
        expected = {f"g[{i}].src": routes for i in range(words)}
        if extra:
            expected[EXTRA] = tuple((0, dest) for bit, dest in routes if bit == 31)

        rtl = base.replace("int N = 22", f"int N = {words}").replace("bit EXTRA = 0", f"bit EXTRA = {extra}")
        masked = explicit = rtl
        for dest, mask in enumerate(MASKS[name]):
            expr = f"(bus & 64'h{HALVES[dest]})"
            if rtl.count(expr) != 1:
                raise ValueError("Expected one mask per parity bit")
            masked = masked.replace(expr, f"(bus & 64'h{mask})")
            indices = [k for k in range(64) if int(mask, 16) & (1 << k)]
            selection = "{" + ", ".join(f"bus[{k}]" for k in indices) + "}"
            explicit = explicit.replace(expr, selection)
        yield name + "_mask", masked, expected
        yield name + "_explicit", explicit, expected


def pressure():
    """Keep genuine live-route pressure separate from redundant masked reads."""
    for name, rtl, _ in cases():
        if name.startswith("halves_"):
            labels = tuple((bit, bit // 32) for bit in range(64))
            expected = {f"g[{i}].src": labels for i in range(65)}
            yield name.replace("halves", "pressure"), rtl.replace("N = 22", "N = 65"), expected


def check(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Preserve the disconnected boundary FF in the gap case.
        script = "read_verilog -sv top.sv; hierarchy -top top; proc; check -assert; write_json net.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, timeout=30, check=True)
        net = json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]

    def bits(name):
        return net["netnames"][name]["bits"]

    ffs, gates = {}, {}
    for cell in net["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2) == 1:
            for q, d in zip(pins["Q"], pins["D"], strict=True):
                ffs[q] = pins["CLK"], d
        elif kind in ("$reduce_xor", "$xor"):
            y, = pins["Y"]
            if kind == "$xor" and (len(pins["A"]) != 1 or len(pins["B"]) != 1):
                raise ValueError("Expected a single-bit XOR")
            gates[y] = pins["A"] + pins.get("B", [])
        else:
            raise ValueError(f"Unexpected gate after constant folding: {kind}")

    launches, actual = {}, {}

    def register(name, data):
        actual[name] = []
        for bit, (q, d) in enumerate(zip(bits(name), data, strict=True)):
            if q in launches or ffs[q] != (bits("src_clk"), d):
                raise ValueError(f"Unexpected FF binding for {name}")
            launches[q] = name, bit

    words = bits("words_i")
    for start in range(0, len(words), 64):
        register(f"g[{start // 64}].src", words[start:start + 64])
    if EXTRA in net["netnames"]:
        register(EXTRA, bits("extra_i"))

    @cache
    def support(bit):
        # A repeated term in an XOR cancels. The resulting set is the
        # exact Boolean support over independent binary FF states.
        if bit == "0":
            return frozenset()
        if bit in launches:
            return frozenset([launches[bit]])
        result = set()
        for term in gates[bit]:
            result.symmetric_difference_update(support(term))
        return frozenset(result)

    for dest, q in zip(range(2), bits("q"), strict=True):
        clock, d = ffs[q]
        if clock != bits("dst_clk"):
            raise ValueError("Unexpected capture clock")
        for name, bit in support(d):
            actual[name].append((bit, dest))
    return {name: tuple(sorted(routes)) for name, routes in actual.items()}


if __name__ == "__main__":
    for name, rtl, expected in chain(cases(), pressure()):
        actual = check(rtl)
        if actual != expected:
            wrong = sorted(key for key in actual.keys() | expected.keys() if actual.get(key) != expected.get(key))
            raise ValueError(f"{name}: incorrect parity support for {wrong[:4]}")
        active = sum(bool(bits) for bits in expected.values())
        pairs = sum(map(len, expected.values()))
        print(f"{name}: {active} active FFs, {len(expected) - active} absent, {pairs} bit pairs")
