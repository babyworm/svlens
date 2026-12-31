"""A task, function or inline statement changes a shared packed write address."""

from dataclasses import dataclass
from itertools import product

SITES = ("inline", "task", "function")
MODES = ("rise", "fall", "low", "overwrite", "copy_before", "copy_after")
RETURNS = {
    "return_one": ("sel[0]", "1'b1"),
    "return_zero": ("sel[0]", "1'b0"),
    "return_low": ("sel[0]", "t"),
    "return_high": ("sel[1]", "a1"),
    "return_word": ("sel[1:0]", "{a1, t}"),
    "return_ascending": ("sel[1:2]", "{a1, t}"),
}


@dataclass(frozen=True)
class SharedUpdate:
    site: str
    mode: str

    sources = ("p", "d", "t", "u", "a1", "a0")
    shared = True
    width = 2
    store = "bare"

    @property
    def name(self):
        return f"shared_updates_{self.site}_{self.mode}"

    def clock(self, source):
        return "src_clk"

    @property
    def addressed(self):
        return self.mode not in ("copy_before", "return_zero")

    @property
    def address_pins(self):
        # The lowered decoder may still read the variable bit even
        # though the other bit is zero and lane 3 is unreachable.
        return ("p",) if self.mode == "return_zero" else ("a0",)

    @property
    def pin_roles(self):
        direct = {s: "data" if s == "u" else "absent" for s in self.sources}
        sampled = direct.copy()
        if self.addressed:
            sampled["d"] = "data"
            controls = {
                "rise": ("p", "a0"),
                "fall": ("p", "a1", "a0"),
                "low": ("a1", "p"),
                "overwrite": ("t", "a0"),
                "copy_after": ("p", "a0"),
                "return_one": ("p",),
                "return_low": ("p", "t"),
                "return_high": ("a0", "a1"),
                "return_word": ("a1", "t"),
                "return_ascending": ("p", "a1"),
            }
            sampled.update({s: "control" for s in controls[self.mode]})
        return {"q": direct, "snapshot": sampled}

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def expected(self, p, d, t, u, a1, a0):
        # Only a definite one takes an if arm. A write to lane 3 needs two ones.
        hit = {
            "rise": p == a0 == "1",
            "fall": p != "1" and a1 == a0 == "1",
            "low": a1 == p == "1",
            "overwrite": t == a0 == "1",
            "copy_before": False,
            "copy_after": p == a0 == "1",
            "return_one": p == "1",
            "return_zero": False,
            "return_low": p == t == "1",
            "return_high": a0 == a1 == "1",
            "return_word": a1 == t == "1",
            "return_ascending": p == a1 == "1",
        }[self.mode]
        return u + (d if hit else u)

    @property
    def rtl(self):
        c = "p" if self.site == "inline" else "c"
        assignment = {
            "low": f"sel[0] = {c};",
            "fall": f"if ({c}) sel[1] = 1'b0;",
        }.get(self.mode, f"if ({c}) sel[1] = 1'b1;")
        declaration = ""
        ascending = self.mode == "return_ascending"
        if ascending:
            assignment = f"if ({c}) sel[0] = 1'b1;"
        target, result = RETURNS.get(self.mode, ("unused[0]", "1'b0"))
        if self.site == "task":
            declaration = f"""    task automatic update(input logic c);
        {assignment}
    endtask
"""
            call = "update(p);"
        elif self.site == "function":
            width = " [1:0]" if ":" in target else ""
            if self.mode not in RETURNS:
                declaration = "    logic [1:0] unused;\n"
            declaration += f"""    function automatic logic{width} update(input logic c);
        {assignment}
        update = {result};
    endfunction
"""
            call = f"{target} = update(p);"
        else:
            call = assignment
            if self.mode in RETURNS:
                call += f"\n        {target} = {result};"
        initial = {"fall": "{a1, a0}", "low": "{a1, 1'b0}"}.get(self.mode, "{1'b0, a0}")
        if ascending:
            initial = "3'b000"
        lines = [f"sel = {initial};"]
        address = "sel[0:1]" if ascending else "sel"
        if self.mode in ("copy_before", "copy_after"):
            declaration = "    logic [1:0] copied;\n" + declaration
            address = "copied"
        if self.mode == "copy_before":
            lines.append("copied = sel;")
        lines.append(call)
        if self.mode == "overwrite":
            lines.append("sel[1] = t;")
        if self.mode == "copy_after":
            lines.extend(("copied = sel;", "sel[1] = 1'b0;"))
        body = "\n        ".join(lines)
        return f"""module top(input logic src_clk, dst_clk, p_i, d_i, t_i, u_i, a1_i, a0_i,
           output logic p, d, t, u, a1, a0, q, snapshot);
    logic [3:0] saved;
    logic {"[0:2]" if ascending else "[1:0]"} sel;
{declaration}    always_ff @(posedge src_clk) begin
        p <= p_i; d <= d_i; t <= t_i; u <= u_i; a1 <= a1_i; a0 <= a0_i;
    end
    always_ff @(posedge dst_clk) begin
        saved = {{4{{u}}}};
        {body}
        saved[{address}] = d;
        saved = {{saved[3], saved[2], saved[1], saved[0]}};
        q <= u;
        snapshot <= saved[3];
    end
endmodule
"""


def cases():
    for site, mode in product(SITES, MODES):
        yield SharedUpdate(site, mode)
    for site, mode in product(("inline", "function"), RETURNS):
        yield SharedUpdate(site, mode)
