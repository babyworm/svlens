"""Rebuild all launch-to-capture dependencies, including selectors on a mixed bus."""

import json
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
RTL = (HERE / "top.sv").read_text()
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate, yosys

# Source indices for each receiver in ascending destination order.
FIRST = (3, 4, 0, 5, 1, 6, 2, 7)
SECOND = (3, 4, 0, 6, 1, 5, 2, 7)
OUTPUTS = ("first", "second", "again", "mixed")


def with_wires():
    # Even FF pairs with identical permutations have distinct intermediate
    # nets. Exchanging just the path identifiers must be observable.
    rtl = RTL
    wires = []
    for name in OUTPUTS[:3]:
        line = next(line for line in RTL.splitlines() if f"{name} <=" in line)
        changed = line
        for i in range(8):
            alias = f"via_{name}_{i}"
            wires.append(f"    wire {alias} = word[{i}];")
            changed = changed.replace(f"word[{i}]", alias)
        rtl = rtl.replace(line, changed)
    for i in (2, 7):
        wires.append(f"    wire choose_{i} = word[{i}];")
        rtl = rtl.replace(f"word[{i}] ?", f"choose_{i} ?")
    return rtl.replace("    always_ff @(posedge dst_clk)", "\n".join(wires) + "\n    always_ff @(posedge dst_clk)")


def pins():
    result = {
        name: {(i, j, "data") for j, i in enumerate(indices)}
        for name, indices in zip(OUTPUTS[:3], (FIRST, SECOND, SECOND), strict=True)
    }
    mixed = {0: [2], 1: [3], 2: [4, 6], 3: [5, 7], 4: [3], 5: [3], 6: [3], 7: [0, 1]}
    result["mixed"] = {(i, j, "data") for j, sources in mixed.items() for i in sources}
    result["mixed"].update({(2, 2, "control"), (2, 3, "control"), (7, 7, "control")})
    return result


def trace(module):
    def bits(name):
        return module["netnames"][name]["bits"]

    drivers = {}
    for cell in module["cells"].values():
        kind, ports = cell["type"], cell["connections"]
        if kind not in ("$dff", "$mux"):
            raise ValueError(f"Unexpected gate {kind}")
        for pos, bit in enumerate(ports["Q" if kind == "$dff" else "Y"]):
            if bit in drivers:
                raise ValueError(f"Duplicate driver for {bit}")
            drivers[bit] = kind, ports, pos

    def d_input(bit, clock):
        kind, ports, pos = drivers[bit]
        if kind != "$dff" or ports["CLK"] != bits(clock):
            raise ValueError(f"Unexpected FF for {bit}")
        return ports["D"][pos]

    sources = bits("word")
    if [d_input(bit, "src_clk") for bit in sources] != bits("din"):
        raise ValueError("Unexpected launch order")
    connections = {}
    for dest in OUTPUTS:
        paths = connections[dest] = set()
        for j, bit in enumerate(bits(dest)):
            wire = d_input(bit, "dst_clk")
            if wire in sources:
                paths.add((sources.index(wire), j, "data"))
                continue
            gate, ports, pos = drivers[wire]
            if gate != "$mux":
                raise ValueError("Expected direct data or a single mux")
            paths.add((sources.index(ports["S"][0]), j, "control"))
            for pin in ("A", "B"):
                paths.add((sources.index(ports[pin][pos]), j, "data"))
    return connections


def captures(tmp, model):
    samples = simulate(tmp, model, """
module tb;
    logic src_clk=0, dst_clk=0;
    logic [7:0] din;
    wire [7:0] first, second, again, mixed;
    top dut(.*);
    initial for (int i=0; i<256; ++i) begin
        din=i[7:0];
        #1 src_clk=1; #1 src_clk=0; #1 dst_clk=1; #1 dst_clk=0;
        $display("%b %b %b %b", first, second, again, mixed);
    end
endmodule
""")
    if len(samples) != 256:
        raise ValueError("Missing binary launches")
    values = [tuple(int(s, 2) for s in line.split()) for line in samples]
    for column, (name, routes) in enumerate(pins().items()):
        actual = {
            (i, j) for i in range(8) for j in range(8)
            if any((row[column] ^ values[k ^ (1 << i)][column]) & (1 << j) for k, row in enumerate(values))
        }
        if actual != {(i, j) for i, j, _ in routes}:
            raise ValueError(f"{model}: missing or unexpected dependency on {name}")
    return values


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        (root / "top.sv").write_text(RTL)
        original = captures(root, "top.sv")
        for rtl in (RTL, with_wires()):
            (root / "top.sv").write_text(rtl)
            if rtl != RTL and captures(root, "top.sv") != original:
                raise ValueError("Adding intermediate wires changed the RTL outputs")
            for stage in ("proc", "proc; opt"):
                yosys(root, "read_verilog -sv top.sv; hierarchy -check -top top; " + stage +
                      "; check -assert; write_json net.json; write_verilog -noattr net.sv")
                net = json.loads((root / "net.json").read_text())["modules"]["top"]
                if trace(net) != pins() or captures(root, "net.sv") != original:
                    raise ValueError(f"{stage}: pin roles or receiver samples changed")
    print(sum(map(len, pins().values())), "active pin pairs of 256 per circuit, 1536 matched captures")
