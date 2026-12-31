"""Opposite arms overwrite different bits of the same packed write address."""

from dataclasses import dataclass

INLINE = ("closed_high", "closed_low", "open_high", "open_low", "then_only", "else_only", "guard")
SHARED = ("runtime", "onehot_0", "onehot_1", "onehot_2")


@dataclass(frozen=True)
class Sample:
    site: str
    mode: str

    sources = ("p", "d", "t", "u", "a1", "a0")
    shared = True
    width = 2
    store = "bare"

    @property
    def name(self):
        return f"correlated_{self.site}_{self.mode}"

    def clock(self, source):
        return "src_clk"

    @property
    def controls(self):
        if self.mode in ("open_high", "open_low"):
            return ("p", "a1", "a0")
        if self.mode == "then_only":
            return ("p", "t", "a0")
        if self.mode == "else_only":
            return ("p", "t", "a1")
        if self.mode == "runtime":
            return ("p", "t", "a1", "a0")
        if self.mode in ("onehot_1", "onehot_2"):
            return ("p",)
        return ()

    @property
    def address_pins(self):
        # Process lowering may retain decoder inputs from an infeasible arm.
        if self.mode == "then_only":
            return ("a1",)
        if self.mode == "else_only":
            return ("a0",)
        if self.mode == "onehot_0":
            return ("p",)
        if not self.controls:
            return ("p", "a1", "a0")
        return ()

    @property
    def addressed(self):
        return not self.address_pins

    @property
    def pin_roles(self):
        direct = {s: "data" if s == "u" else "absent" for s in self.sources}
        sampled = direct.copy()
        if self.controls:
            sampled["d"] = "data"
            sampled.update({src: "control" for src in self.controls})
        return {"q": direct, "snapshot": sampled}

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def expected(self, p, d, t, u, a1, a0):
        # A SystemVerilog if takes its true arm only on a definite one.
        hit = {
            "closed_high": False,
            "closed_low": False,
            "guard": False,
            "open_high": (a0 if p == "1" else a1) == "1",
            "open_low": (a0 if p == "1" else a1) == "0",
            "then_only": p == t == a0 == "1",
            "else_only": p != "1" and a1 == t == "1",
            "runtime": t == "1" and (a0 if p == "0" else a1) == "1",
            "onehot_0": False,
            "onehot_1": p != "1",
            "onehot_2": p == "1",
        }[self.mode]
        return u + (d if hit else u)

    @property
    def rtl(self):
        onehot = self.mode.startswith("onehot_")
        start = "2'b00" if onehot else "{a1, a0}"
        lane = int(self.mode[-1]) if onehot else (0 if self.mode.endswith("_low") else 3)
        c, x = ("p", "t") if self.site == "inline" else ("c", "x")
        zero, one = "1'b0", "1'b1"
        high, low = {
            "closed_high": (zero, zero),
            "open_low": (zero, zero),
            "then_only": (x, zero),
            "else_only": (zero, x),
            "runtime": (x, x),
            "guard": ("~p", "p"),
        }.get(self.mode, (one, one))
        guard = "!" + c if self.mode == "runtime" else c
        update = f"if ({guard}) sel[1] = {high}; else sel[0] = {low};"
        declaration = ""
        if self.site != "inline":
            args = "input logic c" if onehot else "input logic c, input logic x"
            call = "update(p);" if onehot else "update(p, t);"
            if self.site == "task":
                declaration = f"""    task automatic update({args});
        {update}
    endtask
"""
                update = call
            else:
                declaration = f"""    logic [1:0] unused;
    function automatic logic update({args});
        {update}
        update = 1'b0;
    endfunction
"""
                update = "unused[0] = " + call
        return f"""module top(input logic src_clk, dst_clk, p_i, d_i, t_i, u_i, a1_i, a0_i,
           output logic p, d, t, u, a1, a0, q, snapshot);
    logic [3:0] saved;
    logic [1:0] sel;
{declaration}    always_ff @(posedge src_clk) begin
        p <= p_i; d <= d_i; t <= t_i; u <= u_i; a1 <= a1_i; a0 <= a0_i;
    end
    always_ff @(posedge dst_clk) begin
        saved = {{4{{u}}}};
        sel = {start};
        {update}
        saved[sel] = d;
        saved = {{saved[3], saved[2], saved[1], saved[0]}};
        q <= u;
        snapshot <= saved[{lane}];
    end
endmodule
"""


def cases():
    for mode in INLINE:
        yield Sample("inline", mode)
    for mode in SHARED:
        for site in ("inline", "task", "function"):
            yield Sample(site, mode)
