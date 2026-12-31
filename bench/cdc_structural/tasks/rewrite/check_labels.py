"""Compare sequential task updates with the data pins of Yosys registers."""

import csv
import json
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SYNC = """logic f, g, p_sync, t_sync;
    always_ff @(posedge dst_clk) begin
        f <= p;
        g <= t;
    end
    always_ff @(posedge dst_clk) p_sync <= f;
    always_ff @(posedge dst_clk) t_sync <= g;
    always_ff @(posedge dst_clk) mix(p_sync, t_sync);"""


def cases():
    template = (HERE / "top.sv").read_text()
    target = "v = r; v = v ^ l;"
    call = "always_ff @(posedge dst_clk) mix(p, t);"
    if template.count(target) != 1 or template.count(call) != 1:
        raise ValueError("Expected exactly one task body and call")
    with (HERE / "labels.csv").open(newline="") as file:
        cases = list(csv.DictReader(file))
    for row in cases:
        raw = template.replace(target, row["statements"])
        data = row["data"]
        if data not in ("p", "t", "xor"):
            raise ValueError(data)
        yield row["id"] + "_raw", raw, data, False
        yield row["id"] + "_sync", raw.replace(call, SYNC), data, True


def designs():
    for name, rtl, data, sync in cases():
        if sync:
            roles = {src: "join" if data == "xor" else "clean" for src in ("p", "t")}
        else:
            roles = {src: "raw" if data in (src, "xor") else "absent" for src in ("p", "t")}
        yield name, rtl, roles


def classify(rtl, sync):
    # Keep unused chains, but only follow logic that actually drives q.
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl)
        script = "read_verilog -sv top.sv; hierarchy -check -top top; proc; write_json net.json"
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=30)
        net = json.loads(Path(tmp, "net.json").read_text())["modules"]["top"]
    cells = net["cells"].values()

    def bit(name):
        value, = net["netnames"][name]["bits"]
        return value

    def data(name, clock):
        ff, = (c for c in cells if c["connections"].get("Q") == [bit(name)])
        if (ff["type"] != "$dff" or not int(ff["parameters"]["CLK_POLARITY"], 2)
                or ff["connections"]["CLK"] != [bit(clock)]):
            raise ValueError(f"Expected positive-edge FF on {clock} for {name}")
        value, = ff["connections"]["D"]
        return value

    sources = {}
    for src, first in (("p", "f"), ("t", "g")):
        if data(src, "src_clk") != bit(src + "_i"):
            raise ValueError(f"Unexpected source for {src}")
        if sync and (data(first, "dst_clk") != bit(src) or data(src + "_sync", "dst_clk") != bit(first)):
            raise ValueError(f"Broken synchronization chain for {src}")
        sources[bit(src + "_sync" if sync else src)] = src

    value = data("q", "dst_clk")
    if value in sources:
        return sources[value]
    gate, = (c for c in cells if c["connections"].get("Y") == [value])
    pins = gate["connections"]
    if gate["type"] == "$xor" and {pins["A"][0], pins["B"][0]} == set(sources):
        return "xor"
    raise ValueError("Expected a direct copy or an XOR of the two task inputs")


if __name__ == "__main__":
    seen = set()
    for case, design, expected, synchronized in cases():
        actual = classify(design, synchronized)
        if case in seen or actual != expected:
            raise ValueError((case, actual, expected))
        seen.add(case)
    if len(seen) != 16:
        raise ValueError(f"Expected 16 cases, got {len(seen)}")
    print(f"Verified {len(seen)} task rewrites and {2 * len(seen)} source pairs with Yosys.")
