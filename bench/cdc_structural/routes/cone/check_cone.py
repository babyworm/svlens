"""Check per-iteration FF labels using a separately lowered one-bit gate network."""

import csv
import itertools
import json
import subprocess
import tempfile
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = ("a_q", "b_q", "c_q", "d_q")


def cases():
    template = (HERE / "cone.sv").read_text()
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    parameters = ("slot", "cross", "guard")
    variants = [tuple(row[key] for key in parameters) for row in rows]
    if sorted(variants) != list(itertools.product("01", repeat=3)) or len({r["name"] for r in rows}) != 8:
        raise ValueError("Expected all eight distinct slot, cross and guard combinations")
    for row in rows:
        rtl = template
        for key in parameters:
            token = key.upper() + " = 0"
            if rtl.count(token) != 1:
                raise ValueError(f"Unexpected template parameter {token}")
            rtl = rtl.replace(token, key.upper() + " = " + row[key])
        yield row["name"], rtl, {name: row[name] for name in SOURCES}


def classify(rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        # Keep the launch FFs even when their endpoint is unused.
        script = "read_slang --top top top.sv; proc; techmap; opt_expr; check -assert; write_json pins.json"
        subprocess.run(["yosys", "-m", "slang", "-q", "-p", script], cwd=tmp, timeout=30, check=True)
        net = json.loads(Path(tmp, "pins.json").read_bytes())["modules"]["top"]

    def wire(name):
        (bit,) = net["netnames"][name]["bits"]
        return bit

    drivers = {}
    for cell in net["cells"].values():
        kind = cell["type"]
        if kind not in ("$_DFF_P_", "$_OR_", "$_MUX_"):
            raise ValueError(f"Unexpected gate {kind}")
        pins = {}
        for port, bits in cell["connections"].items():
            (pins[port],) = bits
        output = pins["Q" if kind == "$_DFF_P_" else "Y"]
        if output in drivers:
            raise ValueError("Multiple drivers")
        drivers[output] = kind, pins

    def data(name, clock):
        kind, pins = drivers[wire(name)]
        if kind != "$_DFF_P_" or pins["C"] != wire(clock):
            raise ValueError(f"Unexpected FF or clock for {name}")
        return pins["D"]

    for name in SOURCES:
        if data(name, "src_clk") != wire(name[:-1] + "i"):
            raise ValueError(f"Wrong launch input for {name}")
    launch = {wire(name): name for name in SOURCES}
    if len(launch) != len(SOURCES) or wire("first_q") in launch:
        raise ValueError("Aliased FFs")

    # Both inputs of the OR are observable with the other input and first_q low.
    kind, pins = drivers[data("first_q", "dst_clk")]
    role = "data"
    if kind == "$_MUX_":
        if pins["A"] != wire("first_q") or pins["B"] != "1":
            raise ValueError("Expected a conditional set with feedback")
        role = "control"
        kind, pins = drivers[pins["S"]]
    if kind != "$_OR_" or pins["A"] == pins["B"]:
        raise ValueError("Expected two independent OR inputs")
    result: dict[str, str] = dict.fromkeys(SOURCES, "absent")
    for port in ("A", "B"):
        result[launch[pins[port]]] = role
    return result


if __name__ == "__main__":
    counts = Counter()
    for case, rtl, expected in cases():
        actual = classify(rtl)
        if actual != expected:
            raise ValueError(f"{case}: expected {expected}, got {actual}")
        counts.update(actual.values())
    print(f"Verified {sum(counts.values())} directed FF pairs: {dict(counts)}")
