"""A packed temporary can be read without reading every bit of the word."""

from dataclasses import dataclass

COVERED = ("whole", "split", "upper", "reverse", "concat", "gap", "reverse_gap")
RETAINED = ("held", "reverse_held", "held_concat", "reverse_held_concat", "early")
FIELDS = ("case", "cause", "held_bit", "a_d_lsb_first", "q_sources", "snapshot_sources")


@dataclass(frozen=True)
class Sample:
    name: str
    width = 3
    words = ("a",)

    def __post_init__(self):
        if self.name not in (*COVERED, *RETAINED):
            raise ValueError(self.name)

    @property
    def cause(self):
        if self.name == "early":
            return "early_read"
        return "hole" if self.name in RETAINED else "covered"

    @property
    def high(self):
        return 0 if self.name.startswith("reverse") else 2

    @property
    def required(self):
        return frozenset({"a"}) if self.name in RETAINED else frozenset()

    @property
    def held_bit(self):
        return f"a[{self.high}]" if self.required else None

    @property
    def drivers(self):
        return ("u", "t", "p") if self.required else ()

    @property
    def pins(self):
        q = ("t", "u")
        if self.required:
            q = ("a", "u" if self.name.endswith("concat") else "t")
        return {"q": q, "snapshot": ("t",), **({"a": self.drivers} if self.required else {})}

    @property
    def label(self):
        return (self.name, self.cause, self.held_bit or "", " ".join(self.drivers), " ".join(self.pins["q"]), "t")

    def expected(self, previous_p, p, t, u):
        left, right = t, u
        if self.name in RETAINED:
            left, right = previous_p, u if self.name.endswith("concat") else t
        parity = str(int(left != right)) if {left, right} <= {"0", "1"} else "x"
        return parity + t

    @property
    def rtl(self):
        hi, lo = self.high, 2 - self.high
        write = f"a[{lo}] = u; a[1] = t;"
        read = f"a[1:{lo}]"
        if self.name == "whole":
            write = "a[1:0] = {t, u};"
        elif self.name == "upper":
            write, read = "a[1] = u; a[2] = t;", "a[2:1]"
        elif self.name == "concat":
            read = "{a[1], a[0]}"
        elif self.name.endswith("gap"):
            write = f"a[{lo}] = u; a[{hi}] = t;"
            read = f"{{a[{hi}], a[{lo}]}}"
        elif self.name.endswith("held_concat"):
            read = f"{{a[{hi}], a[{lo}]}}"
        elif self.name in RETAINED:
            read = f"a[{hi}:1]"
        late = "        a[2] = u;\n" if self.name == "early" else ""
        return receiver(hi, lo, write, read, late)


def receiver(hi, lo, write, read, late=""):
    return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
    logic [{hi}:{lo}] a;
    always_ff @(posedge src_clk) begin
        p <= p_i; t <= t_i; u <= u_i;
    end
    always_ff @(posedge dst_clk) begin
        {write}
        q <= ^{read};
        snapshot <= t;
{late}        a = {{p, t, u}};
    end
endmodule
"""


def cases():
    return (Sample(name) for name in (*COVERED, *RETAINED))
