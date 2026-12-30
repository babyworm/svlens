"""Check lane labels on the simulated RTL and on two independent Yosys imports."""

import argparse
import json
import sys
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.bindings.branch_effects.check_labels import (
    run,
    synthesize,
)
from bench.cdc_structural.tasks.temporary_coverage.final_value.designs import (
    Sample,
    cases,
)

VECTORS = tuple(map("".join, product("01xz", repeat=4)))
BINARY = tuple(map("".join, product("01", repeat=4)))


def prepare(site, case):
    (site / "top.sv").write_text(case.rtl)
    (site / "vectors.mem").write_text("\n".join(VECTORS) + "\n")
    (site / "tb.sv").write_text(f"""module tb;
    logic src_clk, dst_clk, p_i, t_i, u_i, v_i;
    wire p, t, u, v;
    wire [{case.width-1}:0] q, snapshot;
    logic [3:0] vectors [0:{len(VECTORS)-1}];
    top dut(.*);
    initial begin
        src_clk=0; dst_clk=0;
        $readmemb("vectors.mem", vectors);
        for (integer i=0; i<{len(VECTORS)}; ++i) begin
            {{p_i,t_i,u_i,v_i}} = vectors[i];
            #1 src_clk=1; #1 src_clk=0;
            #1 dst_clk=1; #1 dst_clk=0;
            $display("%b %b", {{p,t,u,v}}, {{q,snapshot}});
        end
    end
endmodule
""")


def dependencies(case, rows):
    # Icarus prints the most significant q bit first. The CSV indexes each word from bit 0.
    live = {}
    for dst, lane in case.lanes:
        index = (case.width if dst == "q" else 2 * case.width) - 1 - lane
        live[dst, lane] = {
            source for i, source in enumerate(case.sources)
            if any(rows[b][index] != rows[b[:i] + "1" + b[i+1:]][index] for b in BINARY if b[i] == "0")
        }
    return live


def replay(site, case, design):
    run(site, "iverilog", "-g2012", "-s", "tb", "-o", "sim", design + ".sv", "tb.sv")
    trace = run(site, "vvp", "sim")
    (site / "sim").unlink()
    (site / (design + ".txt")).write_text(trace)
    rows = [line.split() for line in trace.splitlines()]
    if tuple(v for v, _ in rows) != VECTORS:
        raise ValueError(f"{case.name} {design}: wrong launch history")
    differences = 0
    for vector, word in rows:
        expected = case.expected(*vector)
        if word != expected:
            if design == "top" or vector in BINARY:
                raise ValueError(f"{case.name} {design}: {vector} yielded {word}, expected {expected}")
            differences += 1
    if dependencies(case, dict(rows)) != {lane: set(pins) for lane, pins in case.lanes.items()}:
        raise ValueError(f"{case.name} {design}: binary sensitivity differs from the CSV")
    return differences


class SatWords(Sample):
    """The shared SAT driver needs one integer per output."""

    def expected(self, p, t, u, v):
        result = super().expected(p, t, u, v)
        return int(result[:self.width], 2), int(result[self.width:], 2)


def check_pins(site, case, reader):
    top = json.loads((site / (reader + ".json")).read_text())["modules"]["top"]
    wires = {name: port["bits"] for name, port in top["ports"].items()}
    ff, logic = {}, {}
    for cell in top["cells"].values():
        pins = cell["connections"]
        if cell["type"] == "$dff" and int(cell["parameters"]["CLK_POLARITY"], 2) == 1:
            for q, d in zip(pins["Q"], pins["D"], strict=True):
                ff[q] = (d, pins["CLK"])
        elif cell["type"] in ("$mux", "$xor"):
            bit, = pins["Y"]
            logic[bit] = [(p, "data") for p in pins["A"] + pins["B"]]
            logic[bit].extend((p, "control") for p in pins.get("S", []))
        else:
            raise ValueError(f"{case.name} {reader}: unexpected cell {cell['type']}")
    launches = {wires[s][0]: s for s in case.sources}
    if len(launches) != len(case.sources):
        raise ValueError(f"{case.name} {reader}: merged launches")
    for bit, source in launches.items():
        if ff[bit] != (wires[source + "_i"][0], wires["src_clk"]):
            raise ValueError(f"{case.name} {reader}: wrong source FF {source}")
    for (dst, lane), expected in case.lanes.items():
        d, clock = ff[wires[dst][lane]]
        pending, live = [(d, "data")], set()
        while pending:
            bit, role = pending.pop()
            if bit in launches:
                live.add((launches[bit], role))
            else:
                pending.extend((p, "control" if role == "control" else path) for p, path in logic[bit])
        if clock != wires["dst_clk"] or live != set(expected.items()):
            raise ValueError(f"{case.name} {reader}: wrong D pins or clock at {dst}[{lane}]: {live}")


def verify(out):
    counts = Counter()
    for case in cases():
        site = out / case.name
        site.mkdir(parents=True, exist_ok=True)
        prepare(site, case)
        replay(site, case, "top")
        counts.update(designs=1, rtl=len(VECTORS))
        for reader in ("native", "slang"):
            synthesize(site, SatWords(case.name), reader, sources=case.sources, binary=BINARY, pins=check_pins)
            counts[reader + "_proofs"] += len(BINARY)
            counts[reader + "_pins"] += len(case.lanes)
            for stage in ("proc", "synth"):
                name = reader + "_" + stage
                counts[name + "_xz_diffs"] += replay(site, case, name)
                counts[name + "_binary"] += len(BINARY)
    return dict(counts)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep the generated designs, traces, netlists and SAT scripts")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        print(json.dumps(verify(args.save or Path(tmp)), indent=2))
