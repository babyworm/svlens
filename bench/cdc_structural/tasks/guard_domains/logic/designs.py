"""Change only the first-stage control expression and the optional reset."""

import sys
from dataclasses import dataclass
from itertools import product
from pathlib import Path
from textwrap import indent

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.guard_domains.designs import SITES
from bench.cdc_structural.tasks.guard_domains.designs import Sample as Receiver

KINDS = ("on", "off", "external", "local_inv", "remote_inv", "opposite_inv",
         "mixed", "mixed_input", "async_reset", "sync_reset", "masked_and", "masked_or", "low_bit",
         "absorbed")


@dataclass(frozen=True)
class Sample:
    site: str
    kind: str
    via_wire: bool = False

    def __post_init__(self):
        if self.site not in SITES or self.kind not in KINDS:
            raise ValueError((self.site, self.kind))

    @property
    def name(self):
        return f"logic_{self.site}_{self.kind}" + ("_wire" if self.via_wire else "")

    @property
    def width(self):
        return Receiver(self.site, "dst_pos").width

    @property
    def rtl(self):
        domain = {"remote_inv": "ctrl_pos", "opposite_inv": "dst_neg"}.get(self.kind, "dst_pos")
        rtl = Receiver(self.site, domain).rtl
        head, rest = rtl.split("    always_ff @(posedge dst_clk) begin\n")
        sample, tail = rest.split("    end\n    assign q")
        size = "[1:0] " if self.width == 2 else ""
        event = "posedge dst_clk"
        expr = "sel"
        if self.kind in ("on", "off", "external"):
            head = head.replace(f"    logic {size}sel;\n", "")
            head = head.replace("    always_ff @(posedge dst_clk) sel <= sel_i;\n", "")
            expr = {"external": "sel_i", "on": "2'b00" if size else "1'b1",
                    "off": "2'b01" if size else "1'b0"}[self.kind]
        elif self.kind.endswith("_inv"):
            expr = "~sel"
        elif self.kind in ("mixed", "masked_and", "masked_or", "low_bit", "absorbed"):
            head = head.replace("dst_clk, src_i", "dst_clk, ctrl_clk, src_i")
            head = head.replace("sel_i, output", "sel_i, other_i, output")
            head += f"    logic {size}other;\n    always_ff @(posedge ctrl_clk) other <= other_i;\n"
            expr = {"mixed": "(sel & other)", "masked_and": "(sel | (other & '0))",
                    "masked_or": "(sel & (other | '1))", "low_bit": "(sel | (other & 1'b1))",
                    "absorbed": "(sel | (sel & other))"}[self.kind]
        elif self.kind == "mixed_input":
            expr = "(sel & sel_i)"
        if self.via_wire:
            head += f"    wire {size}tap = {expr};\n"
            expr = "tap"
        sample = sample.replace("sel", expr)
        if self.kind.endswith("_reset"):
            head = head.replace("dst_clk, src_i", "dst_clk, mode_i, src_i")
            if self.kind == "async_reset":
                event += " or negedge mode_i"
            # A task copies its output back with blocking assignment.
            op = "=" if self.site.startswith("task_") else "<="
            sample = f"""        if (!mode_i) begin
            stage1 {op} 1'b0;
            stage2 <= 1'b0;
        end else begin
{indent(sample, '    ')}        end
"""
        return head + f"    always_ff @({event}) begin\n{sample}    end\n    assign q" + tail


def cases():
    for site, kind, via_wire in product(SITES, KINDS, (False, True)):
        yield Sample(site, kind, via_wire)
