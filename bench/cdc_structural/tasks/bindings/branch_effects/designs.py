"""Generate ordered function side effects across an automatic task call."""

from dataclasses import dataclass
from itertools import product

SOURCES = ("p", "t", "u")
TARGETS = ("q", "snapshot")
SITES = ("before", "inside", "after", "inner", "temporary")


@dataclass(frozen=True)
class Sample:
    write: str
    site: str
    domain: str

    @property
    def name(self):
        return f"{self.write}_{self.site}_{self.domain}"

    @property
    def pin_roles(self):
        passthrough = {"p": "absent", "t": "absent", "u": "data"}
        selected = {"p": "data", "t": "control", "u": "absent"}
        return {"q": passthrough, "snapshot": passthrough if self.site == "before" else selected}

    def clock(self, source):
        return "src_clk" if source == "u" else self.domain + "_clk"

    @property
    def labels(self):
        for target, pins in self.pin_roles.items():
            for source, role in pins.items():
                alert = role != "absent" and self.clock(source) != "dst_clk"
                yield (
                    self.name,
                    source,
                    target,
                    self.clock(source),
                    "dst_clk",
                    role,
                    "raw" if alert else "absent",
                )

    def expected(self, p, t, u):
        # Procedural if takes the false arm on X/Z. Bitwise NOT maps Z to X.
        selected = p if t == "1" else {"0": "1", "1": "0"}.get(p, "x")
        return u + (u if self.site == "before" else selected)

    @property
    def rtl(self):
        update = "if (sel) saved = data_in; else saved = ~data_in;"
        if self.write == "local":
            update = """logic next_value;
        if (sel) next_value = data_in; else next_value = ~data_in;
        saved = next_value;"""
        inputs, body, call = "a", "q <= a;", "receive(choose(p, t, u));"
        snap = "snapshot <= saved;"
        if self.site in ("inner", "temporary"):
            inputs, body, call = "a, b, c", "q <= choose(a, b, c);", "receive(p, t, u);"
            if self.site == "temporary":
                body = """logic result;
        result = choose(a, b, c);
        q <= result;"""
        if self.site == "inside":
            body += "\n        " + snap
        elif self.site == "before":
            call = snap + "\n        " + call
        else:
            call += "\n        " + snap
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
    logic saved;
    always_ff @(posedge {self.domain}_clk) begin p <= p_i; t <= t_i; end
    always_ff @(posedge src_clk) u <= u_i;

    function automatic logic choose(input logic data_in, sel, bypass);
        {update}
        choose = bypass;
    endfunction

    task automatic receive(input logic {inputs});
        {body}
    endtask

    always_ff @(posedge dst_clk) begin
        saved = u;
        {call}
    end
endmodule
"""


def cases():
    for args in product(("direct", "local"), SITES, ("src", "dst")):
        yield Sample(*args)
