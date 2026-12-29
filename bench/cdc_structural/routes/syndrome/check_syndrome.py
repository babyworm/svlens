"""Independent per-bit support for seven overlapping column parity checks."""

import csv
import json
import re
import subprocess
import tempfile
from functools import cache
from itertools import chain
from pathlib import Path

HERE = Path(__file__).resolve().parent
CAPTURE = "always_ff @(posedge dst_clk) q <= ^syndrome;"


def designs(large):
    template = (HERE / "syndrome.sv").read_text()
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if [row["name"] for row in rows] != ["direct", "split", "reverse", "guard", "pressure", "pressure_split"]:
        raise ValueError("Missing or duplicated syndrome case")
    for row in rows:
        name, words = row["name"], int(row["words"])
        if name.startswith("pressure") != large:
            continue
        bits = tuple(range(int(row["source_start"]), int(row["source_stop"])))
        labels = {f"g[{i}].src": (row["word_role"], bits) for i in range(words)}
        labels["spare"] = "absent", ()
        if int(row["payload"]):
            labels["payload"] = "data", (0,)

        rtl = template.replace("N = 24", f"N = {words}")
        if name.endswith("split"):
            checks = ", ".join(f"syndrome[{i}]" for i in range(7))
            rtl = rtl.replace("^syndrome;", "^{" + checks + "};")
        elif name == "reverse":
            rtl = rtl.replace("[63:0] bus", "[0:63] bus").replace("[6:0] syndrome", "[0:6] syndrome")
            rtl = rtl.replace("k == 63", "k == 0").replace("Column 63", "Column 0")
            rtl = rtl.replace(CAPTURE, """wire folded = ^syndrome;
    always_ff @(posedge dst_clk) q <= folded;""")
        elif name == "guard":
            rtl = rtl.replace(CAPTURE, """logic payload;
    always_ff @(posedge src_clk) payload <= payload_i;
    always_ff @(posedge dst_clk) q <= (^syndrome) ? payload : 1'b0;""")

        def explicit(match, reverse=name == "reverse"):
            mask = int(match.group(1), 16)
            indices = (63 - k if reverse else k for k in range(64) if mask & (1 << k))
            return "{" + ", ".join(f"bus[{i}]" for i in indices) + "}"

        expanded, count = re.subn(r"\(bus & 64'h([0-9A-F]{16})\)", explicit, rtl)
        if count != 7:
            raise ValueError("Expected seven parity masks")
        yield name + "_mask", rtl, labels
        yield name + "_explicit", expanded, labels


def cases():
    """Yield designs whose final support is below the current trace limit."""
    yield from designs(False)


def pressure():
    """Yield designs with over 4,096 distinct live source bits at capture."""
    yield from designs(True)


def check(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Retain the spare FF and its disconnected column for the negative check.
        script = "read_verilog -sv top.sv; hierarchy -top top; proc; check -assert; write_json net.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, timeout=30, check=True)
        net = json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]

    def bits(name):
        return net["netnames"][name]["bits"]

    def ascending(name):
        return bool(net["netnames"][name].get("upto"))

    ffs, xors, muxes = {}, {}, {}
    for cell in net["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2) == 1:
            for q, d in zip(pins["Q"], pins["D"], strict=True):
                ffs[q] = pins["CLK"], d
        elif kind in ("$reduce_xor", "$xor"):
            y, = pins["Y"]
            if kind == "$xor" and (len(pins["A"]) != 1 or len(pins["B"]) != 1):
                raise ValueError("Expected a scalar XOR")
            xors[y] = pins["A"] + pins.get("B", [])
        elif kind == "$mux":
            y, = pins["Y"]
            muxes[y] = pins
        else:
            raise ValueError(f"Unsupported gate after constant folding: {kind}")

    launches, observed = {}, {}

    def register(name, data):
        observed[name] = "absent", ()
        for bit, (q, d) in enumerate(zip(bits(name), data, strict=True)):
            if q in launches or ffs[q] != (bits("src_clk"), d):
                raise ValueError(f"Unexpected launch wiring for {name}")
            launches[q] = name, bit

    words = bits("words_i")
    for start in range(0, len(words), 64):
        register(f"g[{start // 64}].src", words[start:start + 64])
    register("spare", bits("spare_i"))
    if "payload" in net["netnames"]:
        register("payload", bits("payload_i"))

    @cache
    def support(signal):
        if signal == "0":
            return frozenset()
        if signal in launches:
            return frozenset([launches[signal]])
        terms = set()
        for item in xors[signal]:
            terms.symmetric_difference_update(support(item))
        return frozenset(terms)

    # Check the intermediate bands even if two wrong masks cancel at Q.
    word_names = [name for name in observed if name.startswith("g[")]
    for j in range(7):
        offsets = [k for k in range(63) if (k // 9 - j) % 7 < 3]
        expected = {(name, 63 - k if ascending("bus") else k) for name in word_names for k in offsets}
        wire = bits("syndrome")[6 - j if ascending("syndrome") else j]
        if support(wire) != expected:
            raise ValueError(f"Wrong source bits for syndrome[{j}]")
    omitted = 0 if ascending("bus") else 63
    if support(bits("bus")[63]) != {(name, omitted) for name in word_names} | {("spare", 0)}:
        raise ValueError("The spare FF must drive the omitted column")

    q, = bits("q")
    clock, folded = ffs[q]
    if clock != bits("dst_clk"):
        raise ValueError("Unexpected capture clock")
    role = "data"
    if folded in muxes:
        pins = muxes[folded]
        if pins["A"] != ["0"] or pins["B"] != bits("payload"):
            raise ValueError("Expected a direct payload controlled by parity")
        folded, = pins["S"]
        observed["payload"] = "data", (0,)
        role = "control"
    if sorted(xors[folded]) != sorted(bits("syndrome")):
        raise ValueError("Expected exactly one reduction of all seven checks")
    live = support(folded)
    for name in observed:
        positions = tuple(sorted(bit for source, bit in live if source == name))
        if positions:
            observed[name] = role, positions
    return observed


if __name__ == "__main__":
    for name, rtl, labels in chain(cases(), pressure()):
        actual = check(rtl)
        if actual != labels:
            wrong = sorted(key for key in actual.keys() | labels.keys() if actual.get(key) != labels.get(key))
            raise ValueError(f"{name}: unexpected final support for {wrong[:4]}")
        intermediate = sum(3 * len(bits) for key, (_, bits) in labels.items() if key.startswith("g["))
        final = sum(len(bits) for _, bits in labels.values())
        print(f"{name}: {intermediate} source-to-check pairs, {final} source-to-capture pairs")
