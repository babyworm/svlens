# SPDX-License-Identifier: MIT
"""Emit the RTL and SGDC without consulting the checker or the proof engines."""

import argparse
import csv
from dataclasses import dataclass, replace
from pathlib import Path

HERE = Path(__file__).resolve().parent


@dataclass(frozen=True)
class Circuit:
    parent: str = "div <= ~div;"
    state: str = ""
    reset: str = ""
    send: str = "1"
    take: str = "1"
    gate: str = ""
    falling: str = ""
    clock: str = "s"
    initial_q: int = 0
    event: str = "posedge"
    div_reset: str = "rst_n"
    fixed: str = ""


STOP = Circuit(
    "halted <= halted | stop; if (!halted && !stop) div <= ~div;",
    "logic halted;",
    "halted <= 0;",
    send="halted",
)
ONCE = Circuit("done <= 1; if (!done) div <= ~div;", "logic done;", "done <= 0;", initial_q=1)
FANOUT = Circuit(state="logic valid;", falling="valid <= div;", take="valid")
SELECT = Circuit(
    "half <= ~half; if (half) div <= ~div;",
    "logic half, valid;",
    "half <= 0;",
    falling="valid <= !half;",
    take="valid",
)
GATE = Circuit("if (valid) div <= ~div;", "logic valid;", falling="valid <= go;", gate="!valid")
SAME_EDGE = Circuit("div <= ~div; valid <= div;", "logic valid;", "valid <= 0;", take="valid")

CASES = {
    "direct_toggle": Circuit(),
    "pinned_enable": Circuit(
        "enabled <= enabled; if (enabled) div <= ~div;", "logic enabled;", "enabled <= 0;"
    ),
    "case_enable": Circuit("if (go) div <= ~div;", fixed="go"),
    "case_reset": Circuit(div_reset="div_rst_n", fixed="div_rst_n"),
    "one_shot_hi": ONCE,
    "one_shot_fall": replace(ONCE, event="negedge"),
    "halt_then_send": STOP,
    "same_parent": replace(STOP, clock="p"),
    "q_sample_stable": FANOUT,
    "q_sample_stable_open": replace(FANOUT, take="!valid"),
    "div4_select": SELECT,
    "div4_select_open": replace(SELECT, take="!valid"),
    "enable_gate": GATE,
    "enable_gate_open": replace(GATE, gate="valid"),
    "q_sample": SAME_EDGE,
    "q_sample_open": replace(SAME_EDGE, parent="div <= ~div; valid <= ~div;"),
}


def labels():
    with (HERE / "expected.csv").open() as f:
        rows = list(csv.DictReader(f))
    expected = {r["case"]: r for r in rows}
    if set(expected) != set(CASES) or len(rows) != len(CASES):
        raise ValueError("Missing or duplicated label")
    return expected


def rtl(name, c):
    falling = (
        ""
        if not c.falling
        else f"""
    always_ff @(negedge p or negedge rst_n)
        if (!rst_n) valid <= 0;
        else {c.falling}
"""
    )
    gate = (
        ""
        if not c.gate
        else f"""
    logic gated;
    always_latch if (!base) gated <= {c.gate};
"""
    )
    return f"""// SPDX-License-Identifier: MIT
module {name} (
    input logic s, p, ext, rst_n, div_rst_n, stop, go,
    input logic [1:0] d,
    output logic [1:0] stage2
`ifdef PROBE
    , output logic [1:0] src_q, dst_q,
    output logic saw_edge, saw_load
`endif
);
    logic [1:0] payload;
    logic [1:0] stage1;
    logic div;
    {c.state}
    {falling}
    always_ff @(posedge p or negedge {c.div_reset}) begin
        if (!{c.div_reset}) begin div <= {c.initial_q}; {c.reset} end
        else begin {c.parent} end
    end

`ifdef CUT
    wire base = ext;
`else
    wire base = div;
`endif
    {gate}
    wire raw = {"base & gated" if c.gate else "base"};
`ifdef SETTLED
    // clk2fflogic samples D before a clock transition. The delayed
    // observation sees the values just updated by the parent instead.
    logic leaf;
    always @($global_clock) leaf <= raw;
`else
    wire leaf = raw;
`endif
    always_ff @(posedge {c.clock} or negedge rst_n)
        if (!rst_n) payload <= 0;
        else if ({c.send}) payload <= payload | d;
    always_ff @({c.event} leaf or negedge rst_n) begin
        if (!rst_n) begin stage1 <= 0; stage2 <= 0; end
        else begin
            if ({c.take}) stage1 <= payload;
            stage2 <= stage1;
        end
    end
`ifdef PROBE
    assign src_q = payload;
    assign dst_q = stage1;
    always_ff @({c.event} leaf or negedge rst_n) begin
        if (!rst_n) begin saw_edge <= 0; saw_load <= 0; end
        else begin saw_edge <= 1; if ({c.take}) saw_load <= 1; end
    end
`endif
`ifdef PROVE
    `include "property.svh"
`endif
endmodule
"""


def emit(root, name):
    case = root / name
    case.mkdir(exist_ok=True, parents=True)
    c = CASES[name]
    text = "\n".join(s.rstrip() for s in rtl(name, c).splitlines()) + "\n"
    (case / "top.sv").write_text(text)
    mode = f"""current_design {name}
clock -name p -domain IO -period 10.416666
clock -name s -domain DATA -period 20.833333
clock -name ext -domain EXTERNAL -period 20.833332
reset -name rst_n -value 0 -async
"""
    if c.div_reset != "rst_n":
        mode += f"reset -name {c.div_reset} -value 0 -async\n"
    if c.fixed:
        mode += f"set_case_analysis -name {c.fixed} -value 0\n"
    (case / "mode.sgdc").write_text(mode)
    return case


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output
    for key in CASES:
        emit(out, key)
