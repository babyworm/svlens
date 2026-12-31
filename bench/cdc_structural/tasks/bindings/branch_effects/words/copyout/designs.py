"""Automatic output arguments copy back only after the task body runs."""

from typing import NamedTuple

from bench.cdc_structural.tasks.bindings.branch_effects.words.designs import (
    Sample as Word,
)

DIRECT = ("out_read", "out_swap", "inout_swap", "inout_local", "input_alias")
BRANCH = ("inout_partial", "out_complete", "inout_complete")
PRIMARY = (*DIRECT, "inout_read", *BRANCH)


def render(site):
    direction = "inout" if site.startswith("inout_") else "output"
    partial = site == "inout_partial"
    local = site == "inout_local"
    width = " [1:0]" if partial else ""
    words = f"logic{width} a, b;"
    seed = "a = u; b = t;"
    capture = "q <= a; snapshot <= b;"
    if partial:
        seed = "a = {1'b0, t}; b = {u, 1'b0};"
        capture = "q <= a[0]; snapshot <= b[1];"
    if site.endswith(("_complete", "_unseeded")):
        seed = ""
    args = "p, t, a, a, b" if site == "input_alias" else "p, t, u, a, b"
    if site.startswith("duplicate"):
        args = "p, t, u, a, a"
    swap = "logic tmp; tmp = aa; aa = bb; bb = tmp;"
    complete = "aa = x; bb = y; if (c) aa = y; else bb = ~x;"
    command = {
        "out_read": "aa = x; bb = a;",
        "out_swap": "aa = b; bb = a;",
        "inout_swap": swap,
        "inout_local": swap,
        "input_alias": "aa = x; bb = y;",
        "inout_read": "bb = aa; if (c) aa = x;",
        "inout_partial": "if (c) aa[0] = y; else bb[1] = ~x;",
        "out_complete": complete,
        "inout_complete": complete,
        "out_unseeded": "if (c) aa = x; bb = y;",
        "inout_unseeded": "if (c) aa = x; bb = y;",
        "duplicate": "aa = x; bb = y;",
        "duplicate_reversed": "bb = y; aa = x;",
    }[site]
    decl = "" if local else f"    {words}\n"
    lines = (words if local else "", seed, f"update({args});", capture)
    body = "\n        ".join(line for line in lines if line)
    return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
{decl}    task automatic update(input logic c, x, y, {direction} logic{width} aa, bb);
        {command}
    endtask
    always_ff @(posedge src_clk) begin
        p <= p_i; t <= t_i; u <= u_i;
    end
    always_ff @(posedge dst_clk) begin
        {body}
    end
endmodule
"""


class Sample(Word):
    def __post_init__(self):
        if self.site not in PRIMARY:
            raise ValueError(self.site)

    @property
    def name(self):
        return "copyout_" + self.site

    @property
    def rtl(self):
        return render(self.site)

    @property
    def pin_roles(self):
        q = {"p": "absent", "t": "data", "u": "absent"}
        snap = {"p": "absent", "t": "absent", "u": "data"}
        if self.site not in DIRECT:
            q.update(p="control", u="data")
        if self.site in BRANCH:
            snap.update(p="control", t="data")
        return {"q": q, "snapshot": snap}

    def expected(self, p, t, u):
        if self.site in DIRECT:
            return t + u
        if self.site == "inout_read":
            return (t if p == "1" else u) + u
        return u + u if p == "1" else t + {"1": "0", "0": "1"}.get(t, "x")


def cases():
    return (Sample(site) for site in PRIMARY)


class Control(NamedTuple):
    site: str
    rtl: str


def controls():
    return (Control(site, render(site)) for site in ("out_unseeded", "inout_unseeded", "duplicate",
                                                    "duplicate_reversed"))
