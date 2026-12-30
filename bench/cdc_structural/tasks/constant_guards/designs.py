"""Elaborate one constant actual and one task call per receiver."""

from dataclasses import dataclass
from itertools import product
from pathlib import Path

FORMS = ("if", "case_one", "case_z", "case_item", "mux", "swap", "swap_default", "swap_if")
STATES = "01xz"
TASKS = Path(__file__).with_name("choices.svh").read_text()


@dataclass(frozen=True)
class Sample:
    form: str
    state: str

    def __post_init__(self):
        if self.form not in FORMS or len(self.state) != 1 or self.state not in STATES:
            raise ValueError((self.form, self.state))

    @property
    def name(self):
        return f"constant_{self.form}_{self.state}"

    @property
    def outputs(self):
        return ("dto", "dto_b") if self.form.startswith("swap") else ("dto",)

    @property
    def rtl(self):
        outputs = ", ".join(self.outputs)
        return f"""module top(input logic src_clk, dst_clk, src_i, here_i, output logic {outputs});
    logic src, here;
    always_ff @(posedge src_clk) src <= src_i;
    always_ff @(posedge dst_clk) here <= here_i;
{TASKS}
    always_ff @(posedge dst_clk) choose_{self.form}(1'b{self.state}, src, here, {outputs});
endmodule
"""


def cases():
    for form, state in product(FORMS, STATES):
        yield Sample(form, state)
