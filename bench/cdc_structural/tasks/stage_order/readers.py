"""The four reader D pins in low-to-high order. A dash is a constant zero."""

import csv
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Reader:
    form: str
    pattern: str
    width: int
    pins: tuple[int | None, ...]

    @property
    def name(self):
        return f"{self.form}_{self.pattern}"

    @property
    def repeated(self):
        used = [p for p in self.pins if p is not None]
        return len(set(used)) < len(used)

    @property
    def rtl(self):
        value = {
            "place": "{2'b0, x, 1'b0}", "spread": "{4{x}}", "first": "{4{x[0]}}",
            "turn": "{x[0], x[3:1]}", "twice": "{x[3], x[0], x[2], x[0]}", "copy": "x"
        }[self.pattern]
        size = "[3:0] " if self.width == 4 else ""
        task = ""
        update = "t = " + value.replace("x", "s") + ";"
        if self.form != "inline":
            direct = self.form == "direct"
            output = "" if direct else f", {self.form} logic [3:0] y"
            task = f"""    task automatic route(input logic {size}x{output});
        {"t" if direct else "y"} = {value};
    endtask
"""
            update = "route(s);" if direct else "route(s, t);"
        return f"""module top(input logic clk_a, clk_b, input logic {size}d, output logic [3:0] z);
    logic {size}a, s;
    logic [3:0] t;
{task}    always_ff @(posedge clk_a) a <= d;
    always_ff @(posedge clk_b) s <= a;
    always_ff @(posedge clk_b) begin
        {update}
        z <= t;
    end
endmodule
"""


def cases():
    with Path(__file__).with_name("readers.csv").open() as stream:
        for row in csv.DictReader(stream):
            lanes = tuple(int(row[k]) if row[k] != "-" else None for k in ("z0", "z1", "z2", "z3"))
            for form in ("inline", "output", "direct", "ref"):
                yield Reader(form, row["pattern"], int(row["width"]), lanes)
