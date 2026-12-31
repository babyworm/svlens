"""Independent FF footprint checks for guarded indexed capture."""

import csv
import json
import re
import subprocess
import tempfile
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
PADS = range(47)
SOURCES = range(96)
LOOP = "for (int k = 0; k < P; k++)"
WRITE = "if (trig[k]) q[k] <= d[k];"


def labels():
    def offsets(rule, k):
        if rule == "all_from_zero":
            return tuple(PADS) if k == 0 else ()
        return ({"k": k, "46-k": 46 - k}[rule],)

    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if [row["name"] for row in rows] != ["pins", "ascending", "crossed", "shared"]:
        raise ValueError("Expected four distinct retention patterns")
    for row in rows:
        expected = {f"g_src[{i}].src": ("data", tuple(PADS)) for i in SOURCES}
        expected["sleep_q"] = "control", tuple(PADS)
        for k in PADS:
            for field in ("mode", "status", "sel", "en"):
                column = "enable_offsets" if field == "en" else "mode_status_sel_offsets"
                bits = offsets(row[column], k)
                expected[f"g_pad[{k}].{field}"] = ("control" if bits else "absent"), bits
        yield row["name"], expected


def variants():
    base = (HERE / "retention.sv").read_text()
    body = LOOP + "\n                " + WRITE
    if base.count(body) != 1:
        raise ValueError("Missing guarded loop in template")
    for name, expected in labels():
        loop, write, order, rtl = LOOP, WRITE, PADS, base
        if name == "ascending":
            rtl = rtl.replace("output logic [P-1:0] q", "output logic [0:P-1] q")
            loop = "for (int k = P-1; k >= 0; k--)"
            write = "if (!trig[k]) q[k] <= d[k];"
            order = reversed(PADS)
        elif name == "crossed":
            write = "if (trig[k]) q[k] <= d[P-1-k];"
        elif name == "shared":
            write = "if (trig[0]) q[k] <= d[k];"
        literal = "\n            ".join(re.sub(r"\bk\b", str(k), write) for k in order)
        yield name, rtl.replace(LOOP, loop).replace(WRITE, write), rtl.replace(body, literal), expected


def cases():
    """Yield name, standalone SystemVerilog, source -> (role, destination offsets)."""
    for name, loop, literal, expected in variants():
        yield name + "_loop", loop, expected
        yield name + "_literal", literal, expected


def lower(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Keep unused enable FFs for the shared-guard negative controls.
        script = "read_verilog -sv top.sv; hierarchy -top top; proc; check -assert; write_json pins.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
        return json.loads(Path(tmp, "pins.json").read_bytes())["modules"]["top"]


def footprint(net, receiver="q"):
    def bits(name):
        return net["netnames"][name]["bits"]

    ffs, gates = {}, {}
    for cell in net["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind in ("$dff", "$adff"):
            params = cell["parameters"]
            if int(params["CLK_POLARITY"], 2) != 1:
                raise ValueError("Expected positive-edge capture")
            if kind == "$adff" and (pins["ARST"] != bits("rst_ni") or int(params["ARST_POLARITY"], 2)
                                    or int(params["ARST_VALUE"], 2)):
                raise ValueError("Expected asynchronous active-low reset to zero")
            for q, d in zip(pins["Q"], pins["D"], strict=True):
                if q in ffs:
                    raise ValueError("Multiple FF drivers")
                ffs[q] = d, pins["CLK"], kind
        elif kind in ("$and", "$eq", "$logic_not", "$not", "$mux", "$shiftx"):
            if kind == "$shiftx" and (len(pins["A"]) != 128 or len(pins["B"]) != 7):
                raise ValueError("Expected a fully addressable source bus")
            for y in pins["Y"]:
                gates[y] = kind, pins
        else:
            raise ValueError(f"Unsupported cell {kind}")

    launches = {}

    def register(name, inputs, clk="dst_clk", kind="$dff"):
        for q, d in zip(bits(name), inputs, strict=True):
            if q in launches or ffs[q] != (d, bits(clk), kind):
                raise ValueError(f"Unexpected launch wiring for {name}")
            launches[q] = name

    for i in SOURCES:
        register(f"g_src[{i}].src", [bits("data_i")[i]], "src_clk")
    for k in PADS:
        for field, width in (("en", 1), ("mode", 2), ("sel", 7), ("status", 1)):
            register(f"g_pad[{k}].{field}", bits(field + "_i")[width * k:width * (k + 1)])
    register("sleep_q", bits("sleep_i"), kind="$adff")

    support = defaultdict(set)
    stop = {"0", "1", *bits("sleep_i"), *bits(receiver)}
    for offset, q in zip(PADS, bits(receiver), strict=True):
        d, clock, kind = ffs[q]
        if clock != bits("dst_clk") or kind != "$adff":
            raise ValueError("Unexpected capture clock or reset")
        stack = [(d, "data")]
        seen = set()
        while stack:
            bit, role = stack.pop()
            if bit in stop or (bit, role) in seen:
                continue
            seen.add((bit, role))
            if bit in launches:
                support[bit].add((role, offset))
                continue
            kind, pins = gates[bit]
            if len(pins["Y"]) != 1:
                raise ValueError("Expected a scalar gate in the capture cone")
            for pin, inputs in pins.items():
                if pin == "Y":
                    continue
                control = (kind, pin) in (("$mux", "S"), ("$shiftx", "B"))
                stack.extend((item, "control" if control else role) for item in inputs)

    result = {}
    for q, name in launches.items():
        paths = support[q]
        roles = {role for role, _ in paths}
        if len(roles) > 1:
            raise ValueError(f"Unexpected mixed role for {name}")
        label = next(iter(roles), "absent"), tuple(sorted(offset for _, offset in paths))
        if result.setdefault(name, label) != label:
            raise ValueError(f"Different coverage across source bits for {name}")
    return result


def equivalent(loop, literal):
    # Check the two syntaxes under the same logical async-reset conversion.
    script = """
        read_verilog -sv loop.sv; hierarchy -top top; proc; opt_clean; rename top gold;
        read_verilog -sv literal.sv; proc; opt_clean; rename top gate;
        equiv_make gold gate equiv; hierarchy -top equiv; async2sync;
        equiv_struct; equiv_simple; equiv_status -assert
    """
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "loop.sv").write_text(loop)
        Path(tmp, "literal.sv").write_text(literal)
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    for name, loop, literal, expected in variants():
        for rtl in (loop, literal):
            actual = footprint(lower(rtl))
            if actual != expected:
                wrong = sorted(k for k in actual.keys() | expected.keys() if actual.get(k) != expected.get(k))
                raise ValueError(f"{name}: inconsistent FF footprint for {wrong[:5]}")
        equivalent(loop, literal)
        pairs = sum(bool(bits) for role, bits in expected.values())
        print(f"{name}: loop and literals equivalent, {pairs} active, {len(expected) - pairs} absent")
