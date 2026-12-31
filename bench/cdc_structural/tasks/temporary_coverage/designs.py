"""Blocking stores to a packed word, followed by a simultaneous exchange."""

from dataclasses import dataclass

NAMES = (
    "whole_direct", "whole_task", "split_direct", "split_task",
    "guard_direct", "guard_task", "early_direct", "early_task",
    "overlap_task", "overlap_hole_task", "reverse_task", "reverse_hole_task",
)


@dataclass(frozen=True)
class Sample:
    name: str
    words = ("a", "b")

    def __post_init__(self):
        if self.name not in NAMES:
            raise ValueError(self.name)

    @property
    def cause(self):
        if "_hole_" in self.name:
            return "hole"
        if self.name.startswith("early"):
            return "early_read"
        if self.name.startswith("guard"):
            return "guard"
        return "complete"

    @property
    def required(self):
        return frozenset() if self.cause == "complete" else frozenset({"a"})

    @property
    def width(self):
        return 3 if self.name.startswith(("overlap", "reverse")) else 2

    @property
    def high(self):
        return 0 if self.name.startswith("reverse") else self.width - 1

    @property
    def held_bit(self):
        return f"a[{self.high}]" if self.required else None

    @property
    def drivers(self):
        """D pins of the retained word after opt, from packed offset zero."""
        if not self.required:
            return ()
        return ("u", "p") if self.width == 2 else ("u", "t", "p")

    @property
    def labels(self):
        for word in self.words:
            yield self.name, self.cause, word, self.held_bit if word in self.required else ""

    def expected(self, previous_p, p, t, u):
        fresh = self.cause == "complete" or (self.cause == "guard" and p == "1")
        return u + (t if fresh else previous_p)

    @property
    def rtl(self):
        hi = self.high
        lo = self.width - 1 - hi
        span = f"[{hi}:{lo}]"
        command = "{a, b} = {b, a};"
        task = ""
        if self.name.endswith("_task"):
            command = "put(b, a, a, b);"
            task = f"""    task automatic put(input logic {span} x, y, output logic {span} aa, bb);
        aa = x; bb = y;
    endtask
"""
        capture = f"snapshot <= b[{hi}];"
        if self.name.startswith("whole"):
            seed = "a = {t, p}; b = {p, u};"
        elif self.width == 3:
            # Equal total widths can still miss a bit when the stores overlap.
            first = "a[1] = t;" if self.cause == "hole" else f"a[{hi}:1] = {{t, u}};"
            seed = f"{first} a[1:{lo}] = {{p, p}}; b[{hi}] = p; b[1] = t; b[{lo}] = u;"
        else:
            high = "a[1] = t;"
            if self.cause == "guard":
                high = "if (p) a[1] = t;"
            if self.cause == "early_read":
                high = "snapshot <= a[1]; a[1] = t;"
                capture = ""
            seed = f"a[0] = p; {high} b[1] = p; b[0] = u;"
        body = "\n        ".join(line for line in (seed, command, f"q <= a[{lo}];", capture) if line)
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
    logic {span} a, b;
{task}    always_ff @(posedge src_clk) begin
        p <= p_i; t <= t_i; u <= u_i;
    end
    always_ff @(posedge dst_clk) begin
        {body}
    end
endmodule
"""


def cases():
    return (Sample(name) for name in NAMES)
