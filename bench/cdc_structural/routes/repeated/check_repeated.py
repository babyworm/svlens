"""Verify the producer identity at both the child boundary and the capture FF D pin."""

import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2]))
from conn_arrays.patterns.check_patterns import roots


def cases():
    template = (HERE / "replicated.sv").read_text()
    with (HERE / "labels.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if len({r["name"] for r in rows}) != 8 or len(rows) != 8:
        raise ValueError("Expected eight unique patterns")
    for row in rows:
        labels = row["lsb_first"]
        if len(labels) != 8 or set(labels) - set("ab0"):
            raise ValueError(row)
        dims = {"up": "[0:7]", "down": "[7:0]"}[row["order"]]
        both = {"array": ("", dims), "packed": (dims, "")}
        packed, array = both[row["storage"]]
        rtl = template.replace("UNPACKED", array).replace("PACKED", packed).replace("PATTERN", row["pattern"])
        for offset in range(8):
            index = 7 - offset if row["order"] == "up" else offset
            yield row["name"], offset, rtl.replace("INDEX", str(index)), labels


def check(rtl, offset, labels):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        script = "read_slang --top top top.sv; proc; check -assert; write_json net.json"
        subprocess.run(["yosys", "-q", "-m", "slang", "-p", script], cwd=tmp, timeout=30, check=True)
        m = json.loads(Path(tmp, "net.json").read_bytes())["modules"]["top"]
    flops = [x for x in m["cells"].values() if x["type"] != "$buf"]
    if len(flops) != 3:
        raise ValueError("Expected three FFs")
    for i, ff in enumerate(flops):
        if ff["type"] != "$dff" or not int(ff["parameters"]["CLK_POLARITY"], 2):
            raise ValueError("Expected rising-edge FF")
        for pin in ("Q", "D", "CLK"):
            m["netnames"][f"ff{i}_{pin}"] = {"bits": ff["connections"][pin]}
    net = roots(m, allow_logic=True)
    pins = {tuple(net[f"ff{i}_Q"]): (net[f"ff{i}_CLK"], net[f"ff{i}_D"]) for i in range(3)}
    a, b = net["tx.a"], net["tx.b"]
    if a == b or pins[tuple(a)] != (net["src_clk"], net["x"]) or pins[tuple(b)] != (net["src_clk"], net["y"]):
        raise ValueError("Source mismatch")
    expected = [{"a": a[0], "b": b[0], "0": "0"}[lane] for lane in labels]
    if net["rx.d"] != expected or pins[tuple(net["q"])] != (net["dst_clk"], [expected[offset]]):
        raise ValueError(f"Unexpected lane {offset} of {labels}")


if __name__ == "__main__":
    for name, offset, rtl, labels in cases():
        check(rtl, offset, labels)
    print("Verified 64 producer-to-port lanes and 64 individual FF captures")
