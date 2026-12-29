"""Verify task scratch variables and retained FFs across two destination edges."""

import json
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.bindings.temporaries.samples import SIGNALS, records
from bench.cdc_structural.tasks.priority.arrivals.check_arrivals import simulate, yosys


def cases():
    """One row per original or retained-state control. Unscored names are omitted from both sets."""
    for case, scratch, retained, unknown in records():
        if scratch or retained or not unknown:
            yield case.name, case.rtl, scratch, retained


def ambiguous():
    for case, _, _, unknown in records():
        if unknown:
            yield case.name, case.rtl, unknown


def inventory(top, stage, written, retained, observer):
    """Find the prior Qs feeding receiver Ds, including the third-clock consumer."""
    wires = {k: v["bits"][0] for k, v in top["netnames"].items() if len(v["bits"]) == 1}
    flops, logic = {}, {}
    for cell in top["cells"].values():
        kind, pins = cell["type"], cell["connections"]
        if kind in ("$dff", "$dffe"):
            if int(cell["parameters"]["CLK_POLARITY"], 2) != 1:
                raise ValueError("Expected a positive edge")
            (bit,) = pins["Q"]
            flops[bit] = pins
        elif kind in ("$mux", "$xor", "$not"):
            (bit,) = pins["Y"]
            logic[bit] = [v for k, bits in pins.items() if k != "Y" for v in bits]
        else:
            raise ValueError(f"Unexpected cell {kind}")

    def check(name, clk):
        ff = flops[wires[name]]
        if ff["CLK"] != [wires[clk]]:
            raise ValueError(f"Wrong clock for {name}")
        return ff

    for src in ("p", "t"):
        if (stage == "proc" or src in wires) and check(src, "src_clk")["D"] != [wires[src + "_i"]]:
            raise ValueError(f"Wrong launch for {src}")
    receivers = ["q", "snapshot"] + (["tap"] if observer else [])
    roots = []
    for dst in receivers:
        roots.extend(check(dst, "obs_clk" if dst == "tap" else "dst_clk")["D"])
    present = {v for v in SIGNALS if wires.get(v) in flops}
    for v in present:
        check(v, "dst_clk")
    if stage == "opt":
        aliases = {n for n in present if wires[n] in (wires["q"], wires["snapshot"])}
        if not retained <= present or present - aliases != retained - aliases:
            raise ValueError(f"Unexpected independent storage {present - aliases}")
        return aliases
    if present != written:
        raise ValueError(f"Expected written FFs {written}, found {present}")

    # Stop at FF outputs. A value sampled by tap counts even if q never reads it.
    prior = set()
    while roots:
        wire = roots.pop()
        if wire in logic:
            roots.extend(logic[wire])
        elif wire in flops:
            prior.add(wire)
        elif wire not in ("0", "1"):
            raise ValueError(f"Unknown receiver input {wire}")
    found = {n for n in present if wires[n] in prior}
    if found != retained:
        raise ValueError(f"Expected retained Qs {retained}, found {found}")
    return set()


def clamp_probes(signals):
    steps = []
    for name in sorted(signals):
        for level in (0, 1):
            steps.append(f"""
            initialize();
            launch(vector);
            force dut.{name} = 1'b{level};
            capture();
            $display("{name} %b%b", q, snapshot);
            release dut.{name};""")
    return "".join(steps)


def bench(case, seeded, probes):
    # Release before any edge. A procedural variable keeps the forced seed until its next write.
    init = []
    binary = 1 << len(seeded)
    for index, name in enumerate(sorted(seeded, key=SIGNALS.index)):
        init.append(f"case (seed[{index}])")
        for value in "01xz":
            init.append(f"1'b{value}: force dut.{name} = 1'b{value};")
        init.append(f"endcase #1; release dut.{name};")
        init.append(f'#1; if (dut.{name} !== seed[{index}]) $fatal(1, "cannot seed {name}");')
    observe = ""
    if case.observer:
        observe = """
            #1 obs_clk=1; #1 obs_clk=0;
            if (tap !== previous) $fatal(1, "observer did not see saved");"""
    return f"""
module tb;
    logic src_clk=0, dst_clk=0, obs_clk=0, p_i, t_i, previous;
    logic [3:0] seed;
    wire q, snapshot, tap;
    top dut(.*);
    task initialize;
        previous = seed[0];
        {" ".join(init)}
    endtask
    task launch(input logic [1:0] data);
        {{p_i,t_i}} = data;
        #1 src_clk=1; #1 src_clk=0;
    endtask
    task capture;
        #1 dst_clk=1; #1 dst_clk=0;
    endtask
    initial begin
        for (int start=0; start<{binary + 2 if seeded else 1}; ++start)
        for (int seq=0; seq<16; ++seq) begin
            seed = start=={binary} ? 4'bxxxx : start=={binary + 1} ? 4'bzzzz : start[3:0];
            initialize();
            {observe}
            for (int step=0; step<2; ++step) begin
                launch(seq[2*step +: 2]);
                capture();
                if (q !== ({case.q}) || snapshot !== ({case.snapshot}))
                    $fatal(1, "{case.name} seed=%b seq=%b step=%0d q,snapshot=%b%b",seed,seq[3:0],step,q,snapshot);
                if (step==0 && start<{binary} && seq<4) $display("state %b%b%b", q,snapshot,tap);
                previous = {case.next_saved or "1'bx"};
                {observe}
            end
        end
        seed = 0;
        for (int vector=0; vector<4; ++vector) begin
            {clamp_probes(probes)}
        end
    end
endmodule
"""


def verify(case, scratch, retained, unknown, tmp, counts):
    (tmp / "top.sv").write_text(case.rtl)
    commands = ["read_verilog -sv top.sv", "hierarchy -check -top top", "proc"]
    written = scratch | retained | unknown
    for stage in ("proc", "opt"):
        if stage == "opt":
            commands.append("opt")
        commands += ["check -assert", f"write_json {stage}.json", f"write_verilog -noattr {stage}.sv"]
    yosys(tmp, "; ".join(commands))

    for stage in ("top", "proc", "opt"):
        if stage != "top":
            top = json.loads((tmp / f"{stage}.json").read_text())["modules"]["top"]
            aliases = inventory(top, stage, written, retained, case.observer)
            counts["scratch_aliases"] += len(aliases & scratch)
            counts["retained_aliases"] += len(aliases & retained)
        seeded = retained if stage == "opt" else written
        probes = scratch | unknown if stage == "top" else set()
        binary = 1 << len(seeded)
        try:
            rows = simulate(tmp, f"{stage}.sv", bench(case, seeded, probes))
        except subprocess.CalledProcessError as exc:
            raise ValueError(f"{case.name} {stage}: {exc.stdout or exc}") from exc
        states = [line.split()[1] for line in rows if line.startswith("state ")]
        if len(states) != 4 * binary:
            raise ValueError(f"Incomplete initial-state sweep in {case.name}")
        # The innermost sweep has four launch states. Toggle one older Q
        # while keeping every other seed and both launch bits identical.
        live = {
            name
            for i, name in enumerate(sorted(seeded, key=SIGNALS.index))
            if any(value != states[j ^ (4 << i)] for j, value in enumerate(states))
        }
        if live != retained:
            raise ValueError(f"{case.name} {stage} initial-state dependence {live}, expected {retained}")
        for name in probes:
            seen = [line.split()[1] for line in rows if line.startswith(name + " ")]
            if len(seen) != 8 or (seen[::2] != seen[1::2]) != (name in scratch):
                raise ValueError(f"{case.name}: check the clamp witness for {name}")
        counts[stage + "_sequences"] += (binary + 2 if seeded else 1) * 16
    counts["scratch"] += len(scratch)
    counts["retained"] += len(retained)
    counts["unscored"] += len(unknown)


if __name__ == "__main__":
    totals = Counter()
    with tempfile.TemporaryDirectory() as work:
        for item in records():
            verify(*item, Path(work), totals)
            totals["cases"] += 1
    print(dict(totals))
