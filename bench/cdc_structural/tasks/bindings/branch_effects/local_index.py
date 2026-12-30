"""Blocking address copies, replacements and read order in a single clocked block."""

from dataclasses import dataclass
from itertools import product

MODES = (
    "direct", "forward", "replace_before", "replace_after", "copy_first",
    "replace_first", "high", "low", "high_after", "guarded_high",
    "guarded_store", "chain", "chain_bit", "reverse",
)


@dataclass(frozen=True)
class LocalIndex:
    mode: str
    observed: int

    sources = ("p", "d", "t", "u", "a1", "a0")
    shared = True
    addressed = True

    @property
    def name(self):
        return f"local_index_{self.mode}_r{self.observed}"

    def clock(self, source):
        return "src_clk"

    @property
    def controls(self):
        if self.mode in ("replace_before", "replace_first"):
            return ("p", "t")
        if self.mode == "high":
            return ("p", "a0")
        if self.mode in ("low", "chain_bit"):
            return ("a1", "p")
        if self.mode == "guarded_high":
            return ("p", "t", "a1", "a0")
        if self.mode == "guarded_store":
            return ("t", "a1", "a0")
        return ("a1", "a0")

    @property
    def pin_roles(self):
        direct = {s: "data" if s == "u" else "absent" for s in self.sources}
        sampled = {s: "control" if s in self.controls else "absent" for s in self.sources}
        sampled["d"] = sampled["u"] = "data"
        return {"q": direct, "snapshot": sampled}

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def address(self, p, t, a1, a0):
        # A later replacement of the original selector cannot change a copy.
        if self.mode in ("replace_before", "replace_first"):
            return p + t
        if self.mode == "high" or (self.mode == "guarded_high" and t == "1"):
            return p + a0
        if self.mode in ("low", "chain_bit"):
            return a1 + p
        if self.mode == "reverse":
            return a0 + a1
        return a1 + a0

    def expected(self, p, d, t, u, a1, a0):
        enabled = self.mode != "guarded_store" or t == "1"
        address = self.address(p, t, a1, a0)
        hit = set(address) <= set("01") and int(address, 2) == self.observed
        return u + (d if enabled and hit else u)

    @property
    def rtl(self):
        init = "sel = {a1, a0};"
        replace = "sel = {p, t};"
        write = "saved[sel] = d;"
        copy = "mid = sel;"
        use = "saved[mid] = d;"
        forward = "last = mid;"
        indirect = "saved[last] = d;"
        lines = {
            "direct": ("saved[{a1, a0}] = d;",),
            "forward": (init, write),
            "replace_before": (init, replace, write),
            "replace_after": (init, write, replace),
            "copy_first": (init, copy, replace, use),
            "replace_first": (init, replace, copy, use),
            "high": (init, "sel[1] = p;", write),
            "low": (init, "sel[0] = p;", write),
            "high_after": (init, write, "sel[1] = p;"),
            "guarded_high": (init, "if (t) sel[1] = p;", write),
            "guarded_store": (init, "if (t) " + write),
            "chain": (init, copy, forward, indirect),
            "chain_bit": (init, copy, "mid[0] = p;", forward, "mid[0] = t;", indirect),
            "reverse": ("sel = {a0, a1};", write),
        }[self.mode]
        names = ["sel"] if self.mode != "direct" else []
        if self.mode in ("copy_first", "replace_first", "chain", "chain_bit"):
            names.append("mid")
        if self.mode in ("chain", "chain_bit"):
            names.append("last")
        decl = f"    logic [1:0] {', '.join(names)};\n" if names else ""
        body = "\n        ".join(lines)
        return f"""module top(input logic src_clk, dst_clk, p_i, d_i, t_i, u_i, a1_i, a0_i,
           output logic p, d, t, u, a1, a0, q, snapshot);
    logic [3:0] saved;
{decl}    always_ff @(posedge src_clk) begin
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
    for mode, observed in product(MODES, (3, 1)):
        yield LocalIndex(mode, observed)
