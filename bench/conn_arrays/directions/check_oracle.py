"""Check exact unpacked-array positions using Yosys with the Slang frontend."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def netlist(yosys, rtl, top):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "probe.sv").write_text(rtl)
        script = f"read_slang --top {top} probe.sv; flatten; proc; write_json probe.json"
        subprocess.run([yosys, "-q", "-m", "slang", "-p", script], cwd=tmp, check=True, timeout=30)
        return json.loads(Path(tmp, "probe.json").read_text())["modules"][top]


def compare(module, labels):
    # Preserve floating bits. An optimization pass could substitute X or
    # discard intermediate names. Only follow one-to-one buffer copies.
    drivers = {}
    for cell in module["cells"].values():
        assert cell["type"] == "$buf", cell["type"]
        ports = cell["connections"]
        for dst, src in zip(ports["Y"], ports["A"], strict=True):
            assert dst not in drivers
            drivers[dst] = src

    def origin(bit):
        seen = set()
        while bit in drivers:
            assert bit not in seen
            seen.add(bit)
            bit = drivers[bit]
        assert isinstance(bit, int), "A constant cannot stand in for a floating wire"
        return bit

    def roots(net):
        return [origin(bit) for bit in module["netnames"][net]["bits"]]

    producers = {}
    for source, port in labels["producers"].items():
        assert roots(source) == module["ports"][port]["bits"], source
        for i, bit in enumerate(roots(source)):
            assert bit not in producers
            producers[bit] = (source, i)
    inputs = {bit for p in module["ports"].values() if p["direction"] == "input" for bit in p["bits"]}
    assert producers.keys() == inputs
    outputs = {k for k, p in module["ports"].items() if p["direction"] == "output"}
    assert {case["output"] for case in labels["inputs"].values()} == outputs

    wrong = set()
    for pin, case in labels["inputs"].items():
        actual = roots(pin)
        assert actual == roots(case["output"]), pin
        expected: list[tuple[str, int] | None] = [None] * len(actual)
        for source, (low, high) in case["sources"].items():
            assert 0 <= low <= high < len(actual) and high - low + 1 == len(roots(source))
            assert all(item is None for item in expected[low : high + 1])
            expected[low : high + 1] = [(source, i) for i in range(high - low + 1)]
        gaps = case["gaps"]
        undriven = list(range(gaps[0], gaps[1] + 1)) if gaps else []
        assert [i for i, pair in enumerate(expected) if pair is None] == undriven
        if [producers.get(bit) for bit in actual] != expected:
            wrong.add(pin)
    return wrong


def verify(yosys):
    labels = json.loads((ROOT / "labels.json").read_text())
    rtl = (ROOT / "directions.sv").read_text()
    top = labels["top"]
    wrong = compare(netlist(yosys, rtl, top), labels)
    assert not wrong, wrong
    mutations = {
        "copied.d": ("assign copy_words = words;", "assign copy_words = swapped;"),
        "missing.d": ("assign partial[4]", "assign partial[5]"),
        "nested.d": ("grid[9][7]), p3(d, grid[9][6]", "grid[9][6]), p3(d, grid[9][7]"),
    }
    for pin, (original, changed) in mutations.items():
        assert rtl.count(original) == 1
        mutant = rtl.replace(original, changed)
        wrong = compare(netlist(yosys, mutant, top), labels)
        assert wrong == {pin}, (pin, wrong)
    print("Verified 7 receivers, 60 driven bits and 4 floating bits. Rejected 3 wiring mutations.")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Run without -O to enable checks")
    verify(sys.argv[1] if len(sys.argv) > 1 else "yosys")
