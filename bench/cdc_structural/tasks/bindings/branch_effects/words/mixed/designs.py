"""A blocking write in a task and a formal copied out at return share one edge."""

from bench.cdc_structural.tasks.bindings.branch_effects.words.copyout.designs import (
    Control,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.designs import (
    Sample as Word,
)

# The task's actual arguments are x, y, then its result(s).
PRIMARY = {
    "blocking": ("p, u, b", "ob = y; a = x;"),
    "chained": ("p, u, b", "ob = y; a = x;"),
    "before": ("p, u, b", "ob = a; a = x;"),
    "before_guard": ("p, u, b", "if (y) ob = a; else ob = 0; a = x;"),
    "after_guard": ("p, u, b", "a = x; if (y) ob = a; else ob = 0;"),
    "input_alias": ("p, a, b", "a = x; ob = y;"),
    "output_input": ("p, b, b", "a = y; ob = x;"),
    "guard": ("p, u, b", "if (y) a = x; ob = t;"),
    "same": ("p, u, b", "b = x; a = b; ob = y;"),
    "same_late": ("p, u, b", "ob = y; b = x; a = b;"),
    "same_snapshot": ("p, u, b", "b = x; ob = b; b = y; a = b;"),
    "same_inout": ("p, t, b", "b = x; a = ob; ob = y;"),
    "plain": ("p, u, a, b", "aa = x; ob = y;"),
    "control": ("p, u, b", "ob = y;"),
}
DUPLICATES = {
    "duplicate": "a = x; ob = x; oc = y;",
    "duplicate_rev": "a = x; oc = y; ob = x;",
}


def render(site):
    if site in DUPLICATES:
        args, body = "p, u, b, b", DUPLICATES[site]
        ports = "output logic ob, oc"
    else:
        args, body = PRIMARY[site]
        ports = {"plain": "output logic aa, ob", "same_inout": "inout logic ob"}.get(site, "output logic ob")
    seed = "a = t; b = u;" if site == "blocking" else "put(t, u, a, b);"
    return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
    logic a, b;
    task automatic put(input logic x, y, output logic aa, bb);
        aa = x; bb = y;
    endtask
    task automatic update(input logic x, y, {ports});
        {body}
    endtask
    always_ff @(posedge src_clk) begin
        p <= p_i; t <= t_i; u <= u_i;
    end
    always_ff @(posedge dst_clk) begin
        {seed}
        update({args});
        q <= a; snapshot <= b;
    end
endmodule
"""


class Sample(Word):
    def __post_init__(self):
        if self.site not in PRIMARY:
            raise ValueError(self.site)

    @property
    def name(self):
        return "mixed_" + self.site

    @property
    def rtl(self):
        return render(self.site)

    @property
    def pin_roles(self):
        q, snap = {
            "before": ("p", "t"),
            "before_guard": ("p", "t"),
            "after_guard": ("p", "p"),
            "input_alias": ("p", "t"),
            "output_input": ("u", "p"),
            "guard": ("pt", "t"),
            "same_snapshot": ("u", "p"),
            "same_inout": ("u", "t"),
            "control": ("t", "u"),
        }.get(self.site, ("p", "u"))
        pins = {dst: {s: "data" if s in live else "absent" for s in self.sources}
                for dst, live in (("q", q), ("snapshot", snap))}
        if self.site == "guard":
            pins["q"]["u"] = "control"
        if self.site in ("before_guard", "after_guard"):
            pins["snapshot"]["u"] = "control"
        return pins

    def expected(self, p, t, u):
        if self.site in ("before", "input_alias"):
            return p + t
        if self.site in ("before_guard", "after_guard"):
            value = t if self.site == "before_guard" else p
            return p + (value if u == "1" else "0")
        if self.site == "guard":
            return (p if u == "1" else t) + t
        if self.site in ("output_input", "same_snapshot"):
            return u + p
        if self.site == "same_inout":
            return u + t
        if self.site == "control":
            return t + u
        return p + u


def cases():
    return (Sample(site) for site in PRIMARY)


def controls():
    return (Control(site, render(site)) for site in DUPLICATES)
