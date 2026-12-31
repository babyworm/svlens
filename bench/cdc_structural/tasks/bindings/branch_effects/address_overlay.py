"""Separate index, guard and payload paths across two blocking writes."""

from dataclasses import dataclass
from itertools import product

MODES = ("dynamic_first", "dynamic_last", "fixed_guard", "narrow")


@dataclass(frozen=True)
class AddressOverlay:
    mode: str
    ascending: bool
    written: int
    observed: int

    sources = ("p", "d", "t", "u", "a1", "a0")
    low, size = 0, 4
    shared = True

    @property
    def bounds(self):
        return (0, 3) if self.ascending else (3, 0)

    @property
    def name(self):
        left, right = self.bounds
        return f"address_{self.mode}_{left}_{right}_w{self.written}_r{self.observed}"

    def clock(self, source):
        return "src_clk"

    @property
    def width(self):
        # a1 still toggles independently when the high address bit is tied low.
        return 1 if self.mode == "narrow" else 2

    @property
    def addressed(self):
        return self.observed < 1 << self.width

    @property
    def store(self):
        return "bare" if self.mode == "fixed_guard" else "guard"

    def writes_index(self, sel):
        return self.store == "bare" or sel == "1"

    def decode(self, bits):
        return int(bits, 2)

    @property
    def pin_roles(self):
        hit = self.written == self.observed
        active = self.addressed and not (self.mode == "dynamic_first" and hit)
        guard = hit if self.mode == "fixed_guard" else active
        prior = not hit or self.mode == "fixed_guard"
        return {
            "q": {s: "data" if s == "u" else "absent" for s in self.sources},
            "snapshot": {
                "p": "data" if hit else "absent",
                "d": "data" if active else "absent",
                "t": "control" if guard else "absent",
                "u": "data" if prior else "absent",
                "a1": "control" if active and self.width == 2 else "absent",
                "a0": "control" if active else "absent",
            },
        }

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def expected(self, p, d, t, u, a1, a0):
        bits = ("0" if self.mode == "narrow" else a1) + a0
        match = set(bits) <= set("01") and int(bits, 2) == self.observed
        hit = self.written == self.observed
        if self.mode == "fixed_guard":
            value = p if hit and t == "1" else (d if match else u)
        elif self.mode == "dynamic_first" and hit:
            value = p
        else:
            value = d if match and t == "1" else (p if hit else u)
        return u + value

    @property
    def rtl(self):
        left, right = self.bounds
        indices = range(4) if self.ascending else reversed(range(4))
        parts = ", ".join(f"saved[{i}]" for i in indices)
        addr = "{1'b0, a0}" if self.mode == "narrow" else "{a1, a0}"
        dynamic = f"saved[{addr}] = d;"
        fixed = f"saved[{self.written}] = p;"
        if self.mode == "fixed_guard":
            first, last = dynamic, f"if (t) {fixed}"
        elif self.mode == "dynamic_first":
            first, last = f"if (t) {dynamic}", fixed
        elif self.mode in ("dynamic_last", "narrow"):
            first, last = fixed, f"if (t) {dynamic}"
        else:
            raise ValueError(self.mode)
        return f"""module top(input logic src_clk, dst_clk, p_i, d_i, t_i, u_i, a1_i, a0_i,
           output logic p, d, t, u, a1, a0, q, snapshot);
    logic [{left}:{right}] saved;
    always_ff @(posedge src_clk) begin
        p <= p_i; d <= d_i; t <= t_i; u <= u_i; a1 <= a1_i; a0 <= a0_i;
    end
    always_ff @(posedge dst_clk) begin
        saved = {{4{{u}}}};
        {first}
        {last}
        saved = {{{parts}}};
        q <= u;
        snapshot <= saved[{self.observed}];
    end
endmodule
"""


def cases():
    for mode, ascending, read, hit in product(MODES, (False, True), (0, 3), (True, False)):
        write = read if hit else (read + 1) % 4
        yield AddressOverlay(mode, ascending, write, read)
