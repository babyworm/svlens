"""Two signal names can denote parallel copies or a serial pipeline."""

from dataclasses import dataclass
from itertools import product

FORMS = ("blocking", "copyout", "nba")
ORDERS = ("write_first", "read_first")


@dataclass(frozen=True)
class Sample:
    form: str
    order: str
    guarded: bool = False

    def __post_init__(self):
        if self.form not in FORMS or self.order not in ORDERS:
            raise ValueError((self.form, self.order))

    @property
    def mode(self):
        return "guarded" if self.guarded else "direct"

    @property
    def name(self):
        return f"{self.form}_{self.order}_{self.mode}"

    @property
    def stages(self):
        return 1 if self.form != "nba" and self.order == "write_first" else 2

    @property
    def rtl(self):
        selector = "    logic sel;\n    always_ff @(posedge dst_clk) sel <= sel_i;\n" if self.guarded else ""
        pin = ", sel_i" if self.guarded else ""
        task = ""
        if self.form == "copyout":
            arg = "en, " if self.guarded else ""
            body = "if (en) y = x; else y = 1'b0;" if self.guarded else "y = x;"
            task = f"""    task automatic capture(input logic {arg}x, output logic y);
        {body}
    endtask
"""
            write = "capture(sel, src, stage1);" if self.guarded else "capture(src, stage1);"
        else:
            op = "<=" if self.form == "nba" else "="
            write = f"stage1 {op} src;"
            if self.guarded:
                write = f"if (sel) {write} else stage1 {op} 1'b0;"
        read = "stage2 <= stage1;"
        first, last = (write, read) if self.order == "write_first" else (read, write)
        return f"""module top(input logic src_clk, dst_clk, src_i{pin}, output logic q);
    logic src, stage1, stage2;
    always_ff @(posedge src_clk) src <= src_i;
{selector}{task}    always_ff @(posedge dst_clk) begin
        {first}
        {last}
    end
    assign q = stage2;
endmodule
"""


def cases():
    for guarded, form, order in product((False, True), FORMS, ORDERS):
        yield Sample(form, order, guarded)
