"""Fixed and partially fixed selectors at the time of a packed write."""

from dataclasses import dataclass

MODES = (
    "low_half", "fixed_high", "fixed_chain", "literal", "upper_half",
    "fixed_low", "guarded", "after", "copied", "unlock",
)


@dataclass(frozen=True)
class ConstantIndex:
    mode: str
    observed: int

    sources = ("p", "d", "t", "u", "a1", "a0")
    shared = True
    width = 2
    store = "bare"

    @property
    def name(self):
        return f"constant_index_{self.mode}_r{self.observed}"

    def clock(self, source):
        return "src_clk"

    @property
    def addressed(self):
        if self.mode in ("low_half", "fixed_high", "fixed_chain"):
            return self.observed < 2
        if self.mode == "upper_half":
            return self.observed >= 2
        if self.mode == "fixed_low":
            return self.observed % 2 == 0
        if self.mode == "literal":
            return self.observed == 3
        if self.mode == "copied":
            return self.observed == 1
        return True

    @property
    def pin_roles(self):
        direct = {s: "data" if s == "u" else "absent" for s in self.sources}
        sampled = direct.copy()
        if self.addressed:
            sampled["d"] = "data"
            if self.mode in ("literal", "copied"):
                sampled["u"] = "absent"
            else:
                controls = {
                    "fixed_low": ("a1",),
                    "guarded": ("t", "a1", "a0"),
                    "after": ("a1", "a0"),
                    "unlock": ("p", "a0"),
                }.get(self.mode, ("a0",))
                sampled.update({s: "control" for s in controls})
        return {"q": direct, "snapshot": sampled}

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def expected(self, p, d, t, u, a1, a0):
        # Evaluate the effective address independently of the pin labels.
        address = {
            "literal": "11",
            "upper_half": "1" + a0,
            "fixed_low": a1 + "0",
            "guarded": ("0" if t == "1" else a1) + a0,
            "after": a1 + a0,
            "copied": "01",
            "unlock": p + a0,
        }.get(self.mode, "0" + a0)
        return u + (d if address == f"{self.observed:02b}" else u)

    @property
    def rtl(self):
        init = "sel = {a1, a0};"
        zero = "sel = {1'b0, a0};"
        mask = "sel[1] = 1'b0;"
        write = "saved[sel] = d;"
        lines = {
            "low_half": (zero, write),
            "fixed_high": (init, mask, write),
            "fixed_chain": (init, "mid = sel;", "mid[1] = 1'b0;", "last = mid;", "saved[last] = d;"),
            "literal": ("sel = 2'b11;", write),
            "upper_half": ("sel = {1'b1, a0};", write),
            "fixed_low": (init, "sel[0] = 1'b0;", write),
            "guarded": (init, "if (t) " + mask, write),
            "after": (init, write, mask),
            "copied": ("sel = 2'b01;", "mid = sel;", "sel = 2'b11;", "saved[mid] = d;"),
            "unlock": (zero, "sel[1] = p;", write),
        }[self.mode]
        names = {"fixed_chain": "sel, mid, last", "copied": "sel, mid"}.get(self.mode, "sel")
        body = "\n        ".join(lines)
        return f"""module top(input logic src_clk, dst_clk, p_i, d_i, t_i, u_i, a1_i, a0_i,
           output logic p, d, t, u, a1, a0, q, snapshot);
    logic [3:0] saved;
    logic [1:0] {names};
    always_ff @(posedge src_clk) begin
        p <= p_i; d <= d_i; t <= t_i; u <= u_i; a1 <= a1_i; a0 <= a0_i;
    end
    always_ff @(posedge dst_clk) begin
        saved = {{4{{u}}}};
        {body}
        saved = {{saved[3], saved[2], saved[1], saved[0]}};
        q <= u;
        snapshot <= saved[{self.observed}];
    end
endmodule
"""


def cases():
    for mode in MODES:
        for observed in ((3, 2) if mode == "fixed_low" else (3, 1)):
            yield ConstantIndex(mode, observed)
