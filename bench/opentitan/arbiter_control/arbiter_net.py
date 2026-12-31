"""Lower the pinned socket cut and inspect the pre-optimization FF inputs."""

import json
import subprocess
import sys
from collections.abc import Sequence
from functools import cache
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[2]))
from bench.opentitan.arbiter_paths.earlgrey_score import slots


def sockets():
    ports = slots()
    for device, socket in enumerate(sorted({p.sm1 for p in ports})):
        indices = [i for i, port in enumerate(ports) if port.sm1 == socket]
        indices.sort(key=lambda i: ports[i].host)
        yield socket, indices, ports[indices[0]].device_depth, device


# The sibling checker imports its script-local helpers directly.
sys.path.insert(0, str(HERE.parent / "arbiter_paths"))
try:
    from bench.opentitan.arbiter_paths.check_earlgrey import crossbar, cut
    from bench.opentitan.arbiter_paths.check_oracle import executable, stage
finally:
    sys.path.pop(0)


def stage_cut(checkout, tmp):
    # Reuse the checked instance bindings. Leave payload and device ready free
    # so that a mux input cannot disappear through a tied-off test driver.
    rtl = cut(crossbar(checkout), slots()).split("module changed(")[0]
    rtl = rtl.replace("input wire [40:0] valid,",
                      "input wire [40:0] valid, input wire [4345:0] payload, input wire [18:0] device_ready,")
    for socket, indices, _, device in sockets():
        for i in indices:
            rtl = rtl.replace(f"valid[{i}],106'b0", f"valid[{i}],payload[{106*i}+:106]")
        rtl = rtl.replace(f"tl_sm1_{socket}_ds_d2h = 66'd1",
                          f"tl_sm1_{socket}_ds_d2h = {{65'b0,device_ready[{device}]}}")
    assert rtl.count("payload[") == 41 and rtl.count("device_ready[") == 19
    sources = stage(checkout, tmp)
    sources.remove("probe.sv")
    (tmp / "branch.sv").write_text(rtl)
    return [*sources, "branch.sv"]


def lower(checkout, yosys):
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        sources = stage_cut(checkout, tmp)
        (tmp / "read.ys").write_text(
            f"read_slang --top branch {' '.join(sources)}\nproc\nwrite_json branch.json\n"
        )
        subprocess.run([executable(yosys), "-q", "-m", "slang", "-s", "read.ys"],
                       cwd=tmp, check=True, timeout=120)
        return Net(json.loads((tmp / "branch.json").read_bytes())["modules"]["branch"])


def drive(pins, value):
    return {pin: value >> i & 1 for i, pin in enumerate(pins)}


def sample(read, pins):
    return sum(read(pin) << i for i, pin in enumerate(pins))


class Net:
    def __init__(self, module):
        self.wires = {name: net["bits"] for name, net in module["netnames"].items()}
        self.drivers = {}
        for cell in module["cells"].values():
            for port, direction in cell["port_directions"].items():
                if direction == "output":
                    for i, pin in enumerate(cell["connections"][port]):
                        assert pin not in self.drivers
                        self.drivers[pin] = cell["type"], cell["connections"], i

    def d(self, q):
        bits = []
        for pin in q:
            op, conn, i = self.drivers[pin]
            assert op in ("$dff", "$aldff")
            bits.append(conn["D"][i])
        return bits

    def inputs(self, bit) -> tuple[str, Sequence[int | str]]:
        """Return only the inputs to this output bit, with a mux select first."""
        if bit not in self.drivers:
            return "input", ()
        op, c, i = self.drivers[bit]
        if op in ("$dff", "$aldff"):
            return "state", ()
        a = c["A"]
        if op in ("$buf", "$not"):
            return op, (a[i],)
        if op in ("$and", "$or", "$xor"):
            return op, (a[i], c["B"][i])
        if op in ("$mux", "$bwmux"):
            return "$mux", (c["S"][0 if op == "$mux" else i], a[i], c["B"][i])
        if op == "$demux":
            assert len(c["S"]) == 1
            return ("high" if i >= len(a) else "low"), (c["S"][0], a[i % len(a)])
        if op in ("$reduce_or", "$logic_not"):
            return op, a
        if op in ("$eq", "$logic_and", "$add"):
            assert len(a) == len(c["B"])
            if op == "$logic_and":
                assert len(a) == 1
            n = i + 1 if op == "$add" else len(a)
            return op, a[:n] + c["B"][:n]
        raise ValueError(f"Unexpected gate in the checked cone: {op}")

    def cone(self, boundary=()):
        @cache
        def trace(bit):
            if isinstance(bit, str):
                return set()
            if bit in boundary:
                return {(bit, False)}
            op, args = self.inputs(bit)
            if not args:
                return {(bit, False)}
            parents = set()
            for j, value in enumerate(args):
                select = j == 0 and op in ("$mux", "high", "low")
                parents.update((pin, control or select) for pin, control in trace(value))
            return parents

        return trace

    def evaluate(self, values):
        @cache
        def read(bit):
            if bit in values:
                return values[bit]
            if isinstance(bit, str):
                return int(bit)  # An exercised X or Z must fail the binary check.
            op, args = self.inputs(bit)
            if op == "$mux":
                return read(args[1 + read(args[0])])
            v = [read(arg) for arg in args]
            if op == "$buf":
                return v[0]
            if op in ("$and", "$logic_and"):
                return v[0] & v[1]
            if op == "$xor":
                return v[0] ^ v[1]
            if op in ("$or", "$reduce_or"):
                return int(any(v))
            if op in ("$not", "$logic_not"):
                return int(not any(v))
            if op == "$eq":
                return int(v[:len(v) // 2] == v[len(v) // 2:])
            if op == "$add":
                width = len(v) // 2
                total = sum((v[i] + v[width + i]) << i for i in range(width))
                return (total >> (width - 1)) & 1
            if op in ("low", "high"):
                return int(v[1] and v[0] == (op == "high"))
            raise ValueError(f"No value for pin {bit} ({op})")

        return read
