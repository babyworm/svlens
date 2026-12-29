"""Check every launch-to-capture bit in a packed prefix OR network."""

import csv
import json
import subprocess
import tempfile
from functools import cache
from itertools import chain
from pathlib import Path

HERE = Path(__file__).resolve().parent
TAPS = {"head": 1, "middle": 6, "masked_middle": 6, "last": 15,
        "wide_mask": 15, "wide_clip": 15, "wide_live": 15}


def render(name, words):
    rtl = (HERE / "prefix.sv").read_text().replace("N = 32", f"N = {words}")
    if name in ("masked_middle", "all_mask", "all_mask_literal", "wide_mask"):
        rtl = rtl.replace("req = columns;", "req = columns & 16'hfffb;")
    if name in ("all_clip", "wide_clip"):
        rtl = rtl.replace("req = columns;", "req = {columns[15:3], 1'b0, columns[1:0]};")
    capture = "q <= prefix;"
    if name in TAPS:
        rtl = rtl.replace("output logic [15:0] q", "output logic q")
        rtl = rtl.replace(capture, f"q <= prefix[{TAPS[name]}];")
    elif name == "offset_all":
        rtl = rtl.replace("output logic [15:0] q", "output logic [23:0] q")
        rtl = rtl.replace(capture, "begin q[23:8] <= prefix; q[7:0] <= 8'h0; end")
    elif name == "one_hot":
        rtl = rtl.replace(capture, "q <= prefix & 16'h0040;")
    elif name.endswith("_literal"):
        writes = "".join(f"        q[{i}] <= prefix[{i}];\n" for i in range(16))
        rtl = rtl.replace(capture, "begin\n" + writes + "    end")
    return rtl


def designs(wide):
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    names = set(TAPS) | {"one_hot", "near", "all_mask", "all_clip", "all_mask_literal", "all_literal", "all"}
    names.update(("offset_all", "deep_all", "wide_all"))
    if len(rows) != len(names) or {row["name"] for row in rows} != names:
        raise ValueError("Missing or duplicate prefix configuration")
    for row in rows:
        name = row["name"]
        if name.startswith("wide_") != wide:
            continue
        words = int(row["words"])
        dest = row["dest"]
        routes = []
        for bit in range(int(row["last_column"]) + 1):
            if row["omit"] == str(bit):
                continue
            outputs = range(bit, 16) if dest == "all" else (int(dest),)
            offset = 8 if name == "offset_all" else 0
            routes.extend((bit, k + offset) for k in outputs)
        labels = {f"g[{j}].src": tuple(routes) for j in range(words)}
        labels["extra"] = tuple((0, k) for bit, k in routes if bit == 2)
        yield name, render(name, words), labels


def cases():
    """Yield name, RTL and source -> tuple of (source bit, destination bit)."""
    yield from designs(False)


def pressure():
    """The 256-word cases differ by just one excluded request column."""
    yield from designs(True)


def check(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Keep the FF on the omitted column so absence is independently testable.
        script = "read_verilog -sv top.sv; hierarchy -top top; proc; check -assert; write_json pins.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, timeout=30, check=True)
        net = json.loads(Path(tmp, "pins.json").read_bytes())["modules"]["top"]

    def bits(name):
        return net["netnames"][name]["bits"]

    ffs, gates = {}, {}
    for cell in net["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2) == 1:
            for q, d in zip(pins["Q"], pins["D"], strict=True):
                ffs[q] = pins["CLK"], d
        elif kind in ("$or", "$reduce_or"):
            y, = pins["Y"]
            if kind == "$or" and (len(pins["A"]) != 1 or len(pins["B"]) != 1):
                raise ValueError("Expected a scalar OR")
            gates[y] = pins["A"] + pins.get("B", [])
        else:
            raise ValueError(f"Unexpected gate after constant folding: {kind}")

    launches, actual = {}, {}

    def register(name, inputs):
        actual[name] = []
        for bit, (q, d) in enumerate(zip(bits(name), inputs, strict=True)):
            if q in launches or ffs[q] != (bits("src_clk"), d):
                raise ValueError(f"Unexpected launch FF wiring for {name}")
            launches[q] = name, bit

    words = bits("words_i")
    for offset in range(0, len(words), 16):
        register(f"g[{offset // 16}].src", words[offset:offset + 16])
    register("extra", bits("extra_i"))

    @cache
    def support(signal):
        # Only OR gates and zero remain. Setting all other launches to zero
        # lets each listed launch independently change the capture.
        if signal == "0":
            return frozenset()
        if signal in launches:
            return frozenset([launches[signal]])
        return frozenset().union(*(support(item) for item in gates[signal]))

    if ("extra", 0) not in support(bits("columns")[2]):
        raise ValueError("The extra launch must reach column 2")
    for dest, q in enumerate(bits("q")):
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
            wrong = sorted(key for key in expected.keys() | actual.keys() if actual.get(key) != expected.get(key))
            raise ValueError(f"{name}: unexpected source bit pairs for {wrong[:4]}")
        count = sum(map(len, actual.values()))
        print(f"{name}: {count} active bit pairs, extra FF reaches {len(actual['extra'])} bits")
