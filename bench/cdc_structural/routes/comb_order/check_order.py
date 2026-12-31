"""Compare blocking assignment reads and the value visible after always_comb."""

import csv
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))
from bench.cdc_structural.routes.check_wide import read_pins
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate

SOURCES = "abcds"
OUTPUTS = ("snap_q", "exit_q")


def cases():
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            rtl = f"""module top(input logic src_clk, dst_clk, input logic [4:0] din,
           output logic snap_q, exit_q);
    logic a, b, c, d, s;
    logic tmp, snap;
    always_ff @(posedge src_clk) begin
        a <= din[0]; b <= din[1]; c <= din[2]; d <= din[3]; s <= din[4];
    end
    always_comb begin
        {row['body']}
    end
    always_ff @(posedge dst_clk) begin
        snap_q <= snap;
        exit_q <= tmp;
    end
endmodule
"""
            yield row["name"], rtl, {dst: set(row[dst]) for dst in OUTPUTS}


def graph(rtl):
    wires, flops, cells = read_pins(rtl)

    def ff(name, clock):
        ports = flops[tuple(wires[name])]
        if ports["CLK"] != wires[clock] or len(ports["D"]) != 1:
            raise ValueError(f"Expected a scalar FF on {clock}")
        return ports["D"][0]

    launches = {}
    for name, bit in zip(SOURCES, wires["din"], strict=True):
        if ff(name, "src_clk") != bit:
            raise ValueError("Unexpected launch order")
        launches[wires[name][0]] = name
    via = {}
    for cell in cells.values():
        pins = cell["connections"]
        if cell["type"] == "$dff":
            continue
        if cell["type"] not in ("$mux", "$pmux", "$eq", "$logic_not", "$or", "$xor"):
            raise ValueError(f"Unexpected cell {cell['type']}")
        out, = pins["Y"]
        via[out] = [bit for port, data in pins.items() if port != "Y" for bit in data]
    pins = {}
    for dst in OUTPUTS:
        todo, visited = [ff(dst, "dst_clk")], set()
        while todo:
            bit = todo.pop()
            if bit in visited or not isinstance(bit, int):
                continue
            visited.add(bit)
            if bit not in launches:
                todo.extend(via[bit])
        pins[dst] = {launches[i] for i in visited if i in launches}
    return pins


def influence(tmp, rtl):
    (tmp / "top.sv").write_text(rtl)
    samples = simulate(tmp, "top.sv", """
module tb;
    logic src_clk=0, dst_clk=0;
    logic [4:0] din;
    wire snap_q, exit_q;
    top dut(.*);
    initial for (int i=0; i<32; i++) begin
        din=i;
        #1 src_clk=1; #1 src_clk=0;
        #1 dst_clk=1; #1 dst_clk=0;
        $display("%b%b", snap_q, exit_q);
    end
endmodule
""")
    if len(samples) != 32 or any(row not in ("00", "01", "10", "11") for row in samples):
        raise ValueError("Expected two known outputs for each input")
    return {
        dst: {src for i, src in enumerate(SOURCES)
              if any(row[j] != samples[x ^ (1 << i)][j] for x, row in enumerate(samples))}
        for j, dst in enumerate(OUTPUTS)
    }


if __name__ == "__main__":
    seen = set()
    count = labels = 0
    with tempfile.TemporaryDirectory() as temp:
        for name, top, expected in cases():
            if name in seen:
                raise ValueError(f"Repeated example {name}")
            seen.add(name)
            for view, actual in (("RTL", influence(Path(temp), top)), ("proc", graph(top))):
                if expected != actual:
                    raise ValueError(f"{name} {view}: {actual} != {expected}")
            labels += len(SOURCES) * len(OUTPUTS)
            count += sum(map(len, expected.values()))
    print(f"{len(seen)} cases, {32*len(seen)} captures, {count} active pins, {labels-count} absent")
