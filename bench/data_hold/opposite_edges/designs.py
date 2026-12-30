"""Four digital data-hold controls with two active edges of one clock."""

import re
from dataclasses import dataclass
from pathlib import Path

from bench.cdc_structural.tasks.guard_domains.designs import Sample as Guard

HOLD = Path(__file__).resolve().parents[3] / "tests/cdc/hold"
NAMES = ("selector", "reverse", "source_high", "direct_half")


def half_cycle():
    def module(filename, name):
        rtl = (HOLD / filename).read_text()
        block, = re.findall(rf"^module {name}\b.*?^endmodule\b", rtl, re.MULTILINE | re.DOTALL)
        return block

    top = module("hold_rules.sv", "open_half_cycle")
    top = top.replace("    wire clk_n = ~clk_b;\n", "").replace("posedge clk_n", "negedge clk_b")
    return "\n".join([module("payload_hold.sv", name) for name in ("hold_sync2", "hold_tx")] + [top, ""])


@dataclass(frozen=True)
class Sample:
    name: str

    def __post_init__(self):
        if self.name not in NAMES:
            raise ValueError(self.name)

    @property
    def top(self):
        return "open_half_cycle" if self.name == "direct_half" else "top"

    @property
    def source(self):
        return "open_half_cycle.u_tx.data_a" if self.name == "direct_half" else "top.src"

    @property
    def dest(self):
        return "open_half_cycle.data_b" if self.name == "direct_half" else "top.stage1"

    @property
    def rtl(self):
        if self.name == "direct_half":
            return half_cycle()
        rtl = Guard("inline_if", "dst_neg", via_wire=True).rtl
        if self.name == "reverse":
            rtl = rtl.replace("posedge dst_clk) begin", "negedge dst_clk) begin")
            rtl = rtl.replace("negedge dst_clk) sel", "posedge dst_clk) sel")
        return rtl

    @property
    def sgdc(self):
        if self.name == "source_high":
            return """current_design top
clock -name src_clk -domain A -period 14
clock -name dst_clk -domain B -period 10
set_case_analysis -name src_i -value 1
"""
        return None

    @property
    def late(self):
        return self.name in ("selector", "reverse")

    @property
    def changed(self):
        return self.name != "direct_half"


def cases():
    return (Sample(name) for name in NAMES)
