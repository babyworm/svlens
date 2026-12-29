"""Verify indexed reads against binary captures and two independent synthesis frontends."""

import csv
import json
import subprocess
import sys
import tempfile
from collections import Counter
from functools import cache
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str((HERE / "../../../..").resolve()))

from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate

READERS = {"slang": "read_slang --top top top.sv", "native": "read_verilog -sv top.sv; hierarchy -top top"}


def examples():
    names = set()
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if not name or name in names or None in row or None in row.values():
                raise ValueError(f"Bad indexed read case {row}")
            names.add(name)
            left, right = map(int, row["range"].split(":"))
            n, w = abs(left - right) + 1, int(row["width"])
            starts = [int(row[f"at{a:02b}"]) for a in range(4)]
            if row["op"] not in ("+:", "-:") or not 1 <= w <= n or min(starts) < 0 or max(starts) + w > n:
                raise ValueError(f"{name}: invalid window")
            yield row, n, w, starts


def design(row, n, w, split):
    if split:
        fields = [("p", n, "din"), ("a", 2, "ain")]
        regs = [f"{k}{i}" for k, count, _ in fields for i in range(count)]
        writes = [f"        {k}{i} <= {port}[{i}];" for k, count, port in fields for i in range(count)]
        launch = "\n".join([
            "    logic " + ", ".join(regs) + ";",
            "    always_ff @(posedge src_clk) begin", *writes, "    end",
            f'    wire [{row["range"]}] payload = {{' + ", ".join(reversed(regs[:n])) + "};",
            "    wire [1:0] addr = {a1, a0};",
        ])
    else:
        launch = f"""    logic [{row["range"]}] payload;
    logic [1:0] addr;
    always_ff @(posedge src_clk) begin
        payload <= din;
        addr <= ain;
    end"""
    return f"""module top(input logic src_clk, dst_clk, input logic [{n-1}:0] din, input logic [1:0] ain,
           output logic [{w-1}:0] q);
{launch}
    always_ff @(posedge dst_clk)
        q <= payload[{row["index"]} {row["op"]} {w}];
endmodule
"""


def labels(row, n, w, starts, view):
    pins = {
        "payload": {(s + j, j, "data") for s in starts for j in range(w)},
        "addr": {(i, j, "control") for i in range(2) for j in range(w)
                 if any(starts[a] != starts[a ^ (1 << i)] for a in range(4))},
    }
    if view == "settled":
        return pins
    if view not in READERS:
        raise ValueError(f"Unknown view {view}")
    for item in row[view + "_extra"].split():
        i, j = map(int, item.split(">"))
        if i not in range(n) or j not in range(w) or (i, j, "data") in pins["payload"]:
            raise ValueError(f"Invalid extra route {item}")
        pins["payload"].add((i, j, "data"))
    return pins


def cases(*, split=False, view="settled"):
    for row, n, w, starts in examples():
        pins = labels(row, n, w, starts, view)
        if split:
            pins = {f"{src[0]}{i}": {(0, j, role) for bit, j, role in paths if bit == i}
                    for src, paths in pins.items() for i in range(n if src == "payload" else 2)}
        yield row["name"], design(row, n, w, split), pins


def replay(tmp, model, n, w, starts):
    bench = f"""
module tb;
    logic src_clk = 0, dst_clk = 0;
    logic [{n-1}:0] din;
    logic [1:0] ain;
    wire [{w-1}:0] q;
    top dut(.*);
    initial begin
        for (int x = 0; x < {1 << (n+2)}; x++) begin
            {{ain, din}} = x[{n+1}:0];
            #1 src_clk=1; #1 src_clk=0; #1 dst_clk=1; #1 dst_clk=0;
            $display("%b", q);
        end
    end
endmodule
"""
    words = [int(line, 2) for line in simulate(tmp, model, bench)]
    if len(words) != 1 << (n+2):
        raise ValueError(f"{model}: incomplete captures")
    masks = [0] * (n+2)
    for x, value in enumerate(words):
        if value != ((x >> starts[x >> n]) & ((1 << w) - 1)):
            raise ValueError(f"{model}: wrong result for input {x}")
        for i in range(n+2):
            masks[i] |= value ^ words[x ^ (1 << i)]
    return {
        "payload": {(i, j, "data") for i in range(n) for j in range(w) if masks[i] >> j & 1},
        "addr": {(i, j, "control") for i in range(2) for j in range(w) if masks[n+i] >> j & 1},
    }


def mapped_pins(tmp, view):
    commands = (READERS[view] + "; proc; check -assert; opt -full; techmap; opt -full; check -assert; "
                "write_json gates.json; write_verilog -noattr gates.sv")
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", commands], check=True, cwd=tmp, timeout=30)
    net = json.loads((tmp / "gates.json").read_bytes())["modules"]["top"]
    ports = {k: p["bits"] for k, p in net["ports"].items()}
    drivers = {}
    for cell in net["cells"].values():
        if any(len(v) != 1 for v in cell["connections"].values()):
            raise ValueError("Expected scalar cells after mapping")
        pins = {k: v[0] for k, v in cell["connections"].items()}
        wire = pins["Q" if "Q" in pins else "Y"]
        if wire in drivers:
            raise ValueError("Multiple drivers on mapped wire")
        drivers[wire] = cell["type"], pins
    sources = {wire: (src, i) for port, src in (("ain", "addr"), ("din", "payload"))
               for i, wire in enumerate(ports[port])}

    @cache
    def walk(wire, control=False):
        if wire in ("x", "0", "1"):
            return set()
        kind, conn = drivers[wire]
        if kind == "$_DFF_P_" and [conn["C"]] == ports["src_clk"]:
            src, i = sources[conn["D"]]
            if control != (src == "addr"):
                raise ValueError(f"Unexpected role at {src}[{i}]")
            return {(src, i)}
        if kind not in ("$_MUX_", "$_NOT_", "$_XOR_", "$_AND_", "$_OR_"):
            raise ValueError(f"Unexpected gate {kind}")
        if not control and kind != "$_MUX_":
            raise ValueError(f"Unexpected data operator {kind}")
        return set.union(*(walk(v, control or k == "S") for k, v in conn.items() if k != "Y"))

    result = {"payload": set(), "addr": set()}
    for j, wire in enumerate(ports["q"]):
        kind, conn = drivers[wire]
        if kind != "$_DFF_P_" or [conn["C"]] != ports["dst_clk"]:
            raise ValueError(f"Expected capture FF at offset {j}")
        for src, i in walk(conn["D"]):
            result[src].add((i, j, "control" if src == "addr" else "data"))
    return result


def verify():
    totals = Counter()
    for row, n, w, starts in examples():
        name = row["name"]
        expected = {v: labels(row, n, w, starts, v) for v in ("settled", *READERS)}
        for split in (False, True):
            with tempfile.TemporaryDirectory(prefix=name + "_") as folder:
                tmp = Path(folder)
                (tmp / "top.sv").write_text(design(row, n, w, split))
                for view, reference in expected.items():
                    model = "top.sv" if view == "settled" else "gates.sv"
                    if view != "settled" and mapped_pins(tmp, view) != reference:
                        raise ValueError(f"{name} {split=} {view}: wrong mapped pins")
                    if replay(tmp, model, n, w, starts) != expected["settled"]:
                        raise ValueError(f"{name} {split=} {view}: wrong settled influence")
        totals["cases"] += 1
        totals["pairs"] += (n+2)*w
        totals["captures_per_model_layout"] += 1 << (n+2)
        for view, reference in expected.items():
            totals[view] += len(reference["payload"])
        totals["control"] += len(expected["settled"]["addr"])
    print(dict(totals))


if __name__ == "__main__":
    verify()
