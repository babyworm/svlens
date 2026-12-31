"""Vary the selector clock and edge while retaining the same data path."""

import sys
from dataclasses import dataclass
from itertools import product
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.tasks.guarded_capture.designs import Sample as Receiver

SITES = ("inline_if", "inline_case", "mux", "mux_case", "task_if", "task_case", "task_local")
DOMAINS = {
    "dst_pos": ("posedge", "dst_clk"),
    "dst_neg": ("negedge", "dst_clk"),
    "ctrl_pos": ("posedge", "ctrl_clk"),
}


@dataclass(frozen=True)
class Sample:
    site: str
    domain: str
    via_wire: bool = False
    stages = 2

    def __post_init__(self):
        if self.site not in SITES or self.domain not in DOMAINS:
            raise ValueError((self.site, self.domain))

    @property
    def name(self):
        return f"guard_{self.site}_{self.domain}" + ("_wire" if self.via_wire else "")

    @property
    def selector_edge(self):
        return DOMAINS[self.domain][0]

    @property
    def selector_clock(self):
        return DOMAINS[self.domain][1]

    @property
    def width(self):
        return Receiver(self.site).width

    @property
    def rtl(self):
        rtl = Receiver(self.site).rtl
        if self.selector_clock == "ctrl_clk":
            rtl = rtl.replace("dst_clk, src_i", "dst_clk, ctrl_clk, src_i")
        rtl = rtl.replace("posedge dst_clk) sel", f"{self.selector_edge} {self.selector_clock}) sel")
        if self.via_wire:
            size = "[1:0] " if self.width == 2 else ""
            before, after = rtl.split("sel <= sel_i;")
            before += f"sel <= sel_i;\n    wire {size}tap = sel;\n    wire {size}enable;\n    assign enable = tap;"
            rtl = before + after.replace("sel", "enable")
        return rtl


def cases():
    for site, domain in product(SITES, DOMAINS):
        yield Sample(site, domain)
