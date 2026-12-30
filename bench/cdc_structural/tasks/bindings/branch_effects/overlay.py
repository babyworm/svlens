"""Track a partially overwritten word through a blocking concatenation."""

from dataclasses import dataclass
from itertools import product

RANGES = ((3, 0), (0, 3), (7, 4), (-3, 0))


@dataclass(frozen=True)
class Overlay:
    mode: str
    left: int
    right: int
    written: int
    observed: int

    @property
    def name(self):
        return f"overlay_{self.mode}_{self.left}_{self.right}_w{self.written}_r{self.observed}"

    def clock(self, source):
        return "src_clk"

    @property
    def pin_roles(self):
        hit = self.written == self.observed
        if self.mode == "clear":
            payload, control, prior = True, True, not hit
        elif self.mode == "payload":
            payload, control, prior = hit, True, not hit
        elif self.mode == "guard":
            payload, control, prior = hit, hit, True
        else:
            raise ValueError(self.mode)
        return {
            "q": {"p": "absent", "t": "absent", "u": "data"},
            "snapshot": {
                "p": "data" if payload else "absent",
                "t": "control" if control else "absent",
                "u": "data" if prior else "absent",
            },
        }

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def expected(self, p, t, u):
        # Retaining one lane of the old word need not retain the sampled lane.
        hit = self.written == self.observed
        if self.mode == "clear":
            value = p if t == "1" else ("0" if hit else u)
        elif self.mode == "payload":
            value = "0" if t == "1" else (p if hit else u)
        else:
            value = p if t == "1" and hit else u
        return u + value

    @property
    def rtl(self):
        indices = lanes(self.left, self.right)
        parts = [f"saved[{i}]" for i in indices]
        if self.mode == "guard":
            write = f"if (t) saved[{self.written}] = p;"
        else:
            first, second = ("1'b0", "p") if self.mode == "clear" else ("p", "1'b0")
            write = f"saved[{self.written}] = {first};"
            parts[indices.index(self.observed)] = f"(t === 1'b1) ? {second} : saved[{self.observed}]"
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
    logic [{self.left}:{self.right}] saved;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; u <= u_i; end
    always_ff @(posedge dst_clk) begin
        saved = {{4{{u}}}};
        {write}
        saved = {{{", ".join(parts)}}};
        q <= u;
        snapshot <= saved[{self.observed}];
    end
endmodule
"""


def lanes(left, right):
    step = 1 if left < right else -1
    return range(left, right + step, step)


def cases():
    for mode, (left, right) in product(("clear", "payload", "guard"), RANGES):
        indices = lanes(left, right)
        for pos, observed in enumerate(indices):
            neighbor = indices[(pos + 1) % len(indices)]
            for written in (observed, neighbor):
                yield Overlay(mode, left, right, written, observed)
