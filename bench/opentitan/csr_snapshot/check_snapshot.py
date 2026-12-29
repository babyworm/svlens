"""Check ordered readback copies by exhaustive simulation and a separate FF-pin walk."""

import argparse
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))

from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate
from bench.opentitan.hold_flash.flash import FF, TOP, index

SOURCES = dict.fromkeys(("common_q", "first_q", "second_q", "value_q"), 2)
SINKS = {"a_q": 6, "b_q": 6}
STEM = "u_lc_ctrl."
CLAIMS = ("sw_claim_transition_if_q", "tap_claim_transition_if_q")
STATUS = ("trans_success_q", "trans_cnt_oflw_error_q")
READS = ("u_reg.u_reg_if.rdata", "u_reg_tap.u_reg_if.rdata")


def top_labels():
    """Supply role-specific hypotheses before inspecting any graph."""
    sources = {**dict.fromkeys(CLAIMS, 8), **dict.fromkeys(STATUS, 1)}
    sinks = dict.fromkeys(READS, 32)
    paths = {(s, d): set() for s in sources for d in sinks}
    for claim, dest in zip(CLAIMS, READS, strict=True):
        paths[claim, dest] = {(i, i, "data") for i in range(8)}
        paths[claim, dest].update((i, j, "control") for i in range(8) for j in range(32))
        for j, flag in enumerate(STATUS, 1):
            paths[flag, dest] = {(0, j, "data")}
    return sources, sinks, paths


def cases():
    base = (HERE / "snapshot.sv").read_text()
    move = "        b = a;\n"
    late = base.replace(move, "").replace("        b.owner", move + "        b.owner")
    for name, rtl, inherited in (
        ("snapshot", base, 0),
        ("late", late, 3),
        ("clear", late.replace(move, move + "        b.payload = 2'b00;\n"), 0),
        ("partial", late.replace(move, move + "        b.payload[0] = 1'b0;\n"), 2),
    ):
        paths = {(s, d): set() for s in SOURCES for d in SINKS}
        for owner, dest in zip(("first_q", "second_q"), SINKS, strict=True):
            for i in range(2):
                paths["common_q", dest].add((i, i, "data"))
                paths[owner, dest].add((i, 2 + i, "data"))
                paths["value_q", dest].add((i, 4 + i, "data"))
                for j in range(2):
                    paths[owner, dest].add((i, 4 + j, "control"))
                    if dest == "b_q" and inherited & (1 << j):
                        paths["first_q", dest].add((i, 4 + j, "control"))
        yield name, rtl, paths


def expected(x, name):
    common, first, second, payload = ((x >> i) & 3 for i in range(0, 8, 2))
    a = payload if first == 1 else 0
    b = payload if second == 2 else a & {"snapshot": 0, "late": 3, "clear": 0, "partial": 2}[name]
    return common | first << 2 | a << 4 | (common | second << 2 | b << 4) << 6


BENCH = """
module tb;
    logic src=0, dst=0;
    logic [7:0] din;
    wire [5:0] a_q, b_q;
    top dut(.*);
    initial for (int i=0; i<256; i++) begin
        din=i; #1 src=1; #1 src=0; #1 dst=1; #1 dst=0;
        $display("%b", {b_q, a_q});
    end
endmodule
"""


def check_pins(net, sources, sinks, labels, prefix=""):
    drivers = index(net)
    inputs = {b for v in net["ports"].values() if v["direction"] == "input" for b in v["bits"]}

    def register(name, width):
        bits = net["netnames"][prefix + name]["bits"]
        if len(set(bits)) != width or len(bits) != width:
            raise ValueError(f"Unexpected width or alias at {name}")
        for i, bit in enumerate(bits):
            _, cell, k = drivers[bit]
            pins = cell["connections"]
            if cell["type"] not in FF or pins["Q"][k] != bit:
                raise ValueError(f"Expected a register at {name}[{i}]")
            yield i, bit, pins["D"][k]

    launch = {q: (s, i) for s, width in sources.items() for i, q, _ in register(s, width)}
    if len(launch) != sum(sources.values()):
        raise ValueError("Aliased launch pins")
    actual = {(s, d): set() for s in sources for d in sinks}
    for dst, width in sinks.items():
        for j, _, di in register(dst, width):
            todo, seen = [(di, "data")], set()
            while todo:
                bit, role = todo.pop()
                if (bit, role) in seen or isinstance(bit, str) or bit in inputs:
                    continue
                seen.add((bit, role))
                _, cell, k = drivers[bit]
                kind, pins = cell["type"], cell["connections"]
                if kind in FF:
                    if bit in launch:
                        src, i = launch[bit]
                        actual[src, dst].add((i, j, role))
                elif kind == "$buf":
                    todo.append((pins["A"][k], role))
                elif kind in ("$mux", "$pmux"):
                    todo.append((pins["A"][k], role))
                    todo.extend((b, role) for b in pins["B"][k::len(pins["Y"])])
                    todo.extend((b, "control") for b in pins["S"])
                else:
                    # Conservatively visit every input of other operators.
                    for port, direction in cell["port_directions"].items():
                        if direction == "input":
                            todo.extend((b, role) for b in pins[port])
    if actual != labels:
        raise ValueError(f"Unexpected register paths: {[(k, v ^ labels[k]) for k, v in actual.items() if v != labels[k]]}")


def verify():
    for name, rtl, labels in cases():
        with tempfile.TemporaryDirectory(prefix="readback_") as work:
            tmp = Path(work)
            (tmp / "top.sv").write_text(rtl)
            commands = "read_slang --top top top.sv; proc; check -assert; write_json net.json; write_verilog -noattr lowered.sv"
            subprocess.run(["yosys", "-q", "-m", "slang", "-p", commands], cwd=tmp, check=True, timeout=30)
            check_pins(json.loads((tmp / "net.json").read_bytes())["modules"]["top"], SOURCES, SINKS, labels)
            for model in ("top.sv", "lowered.sv"):
                samples = [int(v, 2) for v in simulate(tmp, model, BENCH)]
                if samples != [expected(x, name) for x in range(256)]:
                    raise ValueError(f"Capture mismatch on {name} in {model}")
                for i in range(8):
                    delta = 0
                    for x in range(256):
                        delta |= samples[x] ^ samples[x ^ (1 << i)]
                    src = list(SOURCES)[i // 2]
                    live = {j + n * 6 for n, d in enumerate(SINKS) for k, j, _ in labels[src, d] if k == i % 2}
                    if live != {j for j in range(12) if delta & (1 << j)}:
                        raise ValueError(f"Input {i} influence changed in {name} on {model}")
        print(f"{name}: 256 binary captures per representation and {sum(map(len, labels.values()))} role paths")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net", type=Path, help="Flattened Yosys-Slang Earlgrey netlist")
    parser.add_argument("--checkout", type=Path, default=HERE.parent / ".ot-src")
    args = parser.parse_args()
    verify()
    if args.net:
        for line in (HERE / "sources.sha256").read_text().splitlines():
            digest, path = line.split()
            if hashlib.sha256((args.checkout / path).read_bytes()).hexdigest() != digest:
                raise ValueError(f"Unexpected upstream revision in {path}")
        with args.net.open() as stream:
            check_pins(json.load(stream)["modules"][TOP], *top_labels(), prefix=STEM)
        print("Verified both Earlgrey readback ports, including private and shared fields")
