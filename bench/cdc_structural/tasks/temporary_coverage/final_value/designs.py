"""Final blocking writes and earlier snapshots on one destination edge."""

import csv
from dataclasses import dataclass
from pathlib import Path

SCALAR = {
    "whole": "q = u;",
    "ifelse": "if (p) q = u; else q = v;",
    "guard": "if (p) q = u;",
    "read": "q = q ^ u;",
    "if_read": "if (p) q = u; else q = q ^ v;",
}
PACKED = {
    "union": "q[0] = p; q[1] = v;",
    "union_one": "q[0] = p;",
    "union_high": "q[1] = v;",
    "union_concat": "{q[0], q[1]} = {p, v};",
    "union_read": "q[0] = p; q[1] = q[1] ^ v;",
}
with Path(__file__).with_name("labels.csv").open(newline="") as stream:
    rows = list(csv.DictReader(stream))
if [r["case"] for r in rows] != [*SCALAR, *PACKED]:
    raise ValueError("labels.csv and the generated cases disagree")
LABELS = {r["case"]: r for r in rows}


def xor(a, b):
    return str(int(a != b)) if {a, b} <= {"0", "1"} else "x"


@dataclass(frozen=True)
class Sample:
    name: str
    sources = ("p", "t", "u", "v")

    def __post_init__(self):
        if self.name not in SCALAR and self.name not in PACKED:
            raise ValueError(self.name)

    @property
    def width(self):
        return 2 if self.name in PACKED else 1

    @property
    def lanes(self):
        row = LABELS[self.name]
        return {(dst, i): {s: role for role in ("data", "control")
                           for s in row.get(f"{dst}{i}_{role}", "").split()}
                for dst in ("q", "snapshot") for i in range(self.width)}

    @property
    def pin_roles(self):
        roles: dict[str, dict[str, str]] = {dst: dict.fromkeys(self.sources, "absent") for dst in ("q", "snapshot")}
        for (dst, _), pins in self.lanes.items():
            roles[dst].update(pins)
        return roles

    @property
    def pins(self):
        return {dst: tuple(s for s, role in pins.items() if role != "absent")
                for dst, pins in self.pin_roles.items()}

    def expected(self, p, t, u, v):
        # An unknown condition takes the else branch of a procedural if.
        if self.width == 1:
            q = {"whole": u, "ifelse": u if p == "1" else v, "guard": u if p == "1" else t,
                 "read": xor(t, u), "if_read": u if p == "1" else xor(t, v)}
            return q[self.name] + t
        q = {"union": v + p, "union_one": t + p, "union_high": v + u,
             "union_concat": v + p, "union_read": xor(t, v) + p}
        return q[self.name] + t + u

    @property
    def rtl(self):
        width, seed, writes = ("[1:0] ", "{t, u}", PACKED) if self.width == 2 else ("", "t", SCALAR)
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i, v_i,
           output logic p, t, u, v, output logic {width}q, snapshot);
    always_ff @(posedge src_clk) begin
        p <= p_i; t <= t_i; u <= u_i; v <= v_i;
    end
    always @(posedge dst_clk) begin
        q = {seed};
        snapshot <= q;
        {writes[self.name]}
    end
endmodule
"""


def cases():
    return (Sample(name) for name in (*SCALAR, *PACKED))
