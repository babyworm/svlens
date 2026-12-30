"""Equivalent binary receiver functions in different RTL forms."""

from dataclasses import dataclass
from itertools import product

SITES = ("task_if", "task_case", "task_local", "inline_if", "inline_case",
         "mux", "mux_case", "remote", "two_data", "single")


@dataclass(frozen=True)
class Sample:
    site: str

    def __post_init__(self):
        if self.site not in SITES:
            raise ValueError(self.site)

    @property
    def name(self):
        return "guarded_" + self.site

    @property
    def selector_clock(self):
        return "ctrl_clk" if self.site == "remote" else "dst_clk"

    @property
    def stages(self):
        return 1 if self.site == "single" else 2

    @property
    def width(self):
        return 2 if self.site.endswith("_case") else 1

    @property
    def roles(self):
        pins = {"src": "data", "sel": "control"}
        if self.site == "two_data":
            pins["other"] = "data"
        return pins

    @property
    def candidate(self):
        return self.stages == 2 and self.selector_clock == "dst_clk" and "other" not in self.roles

    def vectors(self, alphabet):
        for bits in product(alphabet, repeat=1 + self.width + int("other" in self.roles)):
            yield bits[0], "".join(bits[1:1 + self.width]), bits[-1] if "other" in self.roles else "0"

    def expected(self, src, sel, other="0"):
        take = "00" if self.width == 2 else "1"
        if sel == take:
            return src
        # Unlike procedural if and case, ?: merges its arms on an unknown selector.
        uncertain = ("x" in sel or "z" in sel) and (self.width == 1 or "1" not in sel)
        if uncertain and self.site in ("mux", "mux_case", "two_data", "remote", "single") and src != other:
            return "x"
        return other

    @property
    def rtl(self):
        two = "other" in self.roles
        auxiliary = ", ctrl_clk" if two or self.site == "remote" else ""
        width = "[1:0] " if self.width == 2 else ""
        pins = ", other_i" if two else ""
        regs = ", stage2" if self.stages == 2 else ""
        extra = """
    logic other;
    always_ff @(posedge ctrl_clk) other <= other_i;""" if two else ""
        task = ""
        if self.site.startswith("task_"):
            body = {
                "task_if": "if (en) result = x; else result = 0;",
                "task_local": "logic held; held = 0; if (en) held = x; result = held;",
                "task_case": "case (en) 2'd0: result = x; default: result = 0; endcase",
            }[self.site]
            task = f"""    task automatic capture(input logic {width}en, input logic x, output logic result);
        {body}
    endtask
"""
            update = "capture(sel, src, stage1);"
        elif self.site == "inline_if":
            update = "if (sel) stage1 <= src; else stage1 <= 0;"
        elif self.site == "inline_case":
            update = "case (sel) 2'd0: stage1 <= src; default: stage1 <= 0; endcase"
        else:
            guard = "sel == 2'd0" if self.width == 2 else "sel"
            fallback = "other" if two else "1'b0"
            update = f"stage1 <= {guard} ? src : {fallback};"
        # Sample the previous stage before the task's blocking copy-out.
        if self.stages == 2:
            update = "stage2 <= stage1;\n        " + update
        return f"""module top(input logic src_clk, dst_clk{auxiliary}, src_i{pins},
           input logic {width}sel_i, output logic q);
    logic src, stage1{regs};
    logic {width}sel;
    always_ff @(posedge src_clk) src <= src_i;
    always_ff @(posedge {self.selector_clock}) sel <= sel_i;{extra}
{task}    always_ff @(posedge dst_clk) begin
        {update}
    end
    assign q = stage{self.stages};
endmodule
"""


def cases():
    return (Sample(site) for site in SITES)
