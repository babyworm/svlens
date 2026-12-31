"""Task alternatives writing different words at a receiving clock edge."""

from dataclasses import dataclass

SITES = (
    "shared", "full", "case", "binary", "double", "double_copy", "inline", "same",
    "old_guard", "old_rhs", "local", "input", "output", "output_seed", "inout", "nba",
)


@dataclass(frozen=True)
class Sample:
    site: str
    sources = ("p", "t", "u")

    def __post_init__(self):
        if self.site not in SITES:
            raise ValueError(self.site)

    @property
    def name(self):
        return f"words_{self.site}"

    def clock(self, source):
        return "src_clk"

    @property
    def pin_roles(self):
        q = {"p": "control", "t": "data", "u": "absent"}
        snap = {"p": "control", "t": "absent", "u": "data"}
        if self.site == "old_guard":
            q["p"] = "both"
        if self.site in ("old_rhs", "double_copy"):
            q["u"] = "data"
        if self.site == "double_copy":
            snap["t"] = "data"
        return {"q": q, "snapshot": snap}

    @property
    def labels(self):
        for dst, pins in self.pin_roles.items():
            for src, role in pins.items():
                alert = "absent" if role == "absent" else "raw"
                yield self.name, src, dst, self.clock(src), "dst_clk", role, alert

    def expected(self, p, t, u):
        if self.site == "double_copy":
            return t + {"1": "0", "0": "1"}.get(t, "x") if p == "1" else u + u
        if p == "1":
            return t + "0"
        if self.site == "binary" and p != "0":
            return "00"
        prior = {"old_guard": p, "old_rhs": u}.get(self.site, "0")
        return prior + u

    @property
    def rtl(self):
        site = self.site
        words = "logic a, b;" if site == "full" else "logic [1:0] a, b;"
        seed = "a = '0; b = '0;"
        if site == "old_guard":
            seed += " a[1] = p;"
        if site == "old_rhs":
            seed += " a[1] = u;"
        left = "a" if site == "full" else "a[1]"
        right = {"same": "a[0]", "full": "b"}.get(site, "b[0]")
        capture = f"q <= {left}; snapshot <= {right};"
        updates = {
            "case": "case (c) 1'b1: a[1] = x; default: b[0] = y; endcase",
            "binary": "case (c) 1'b1: a[1] = x; 1'b0: b[0] = y; endcase",
            "old_guard": "if (a[1]) a[1] = x; else b[0] = y;",
            "old_rhs": "if (c) a[1] = x; else b[0] = a[1];",
            "double": """if (c) begin a[1] = x; b[0] = 0; end
        else begin a[1] = 0; b[0] = y; end""",
            "double_copy": """if (c) begin a[1] = x; b[0] = ~a[1]; end
        else begin b[0] = y; a[1] = b[0]; end""",
            "nba": """if (c) begin q <= x; snapshot <= 0; end
        else begin q <= 0; snapshot <= y; end""",
        }
        command = updates.get(site, f"if (c) {left} = x; else {right} = y;")
        params = "input logic c, x, y"
        call = "update(p, t, u);"
        if site in ("input", "output", "output_seed", "inout"):
            direction = "output" if site == "output_seed" else site
            params += f", {direction} logic [1:0] a, b"
            call = "update(p, t, u, a, b);"
            if direction == "output":
                command = seed + "\n        " + command
                if site == "output":
                    seed = ""
        if site == "local":
            command = f"{words}\n        {seed}\n        {command}"
            words = seed = ""
        if site in ("local", "input"):
            command += "\n        " + capture
            capture = ""
        if site == "nba":
            words = seed = capture = ""
        declaration = f"""    task automatic update({params});
        {command}
    endtask
"""
        if site == "inline":
            declaration = ""
            call = "if (p) a[1] = t; else b[0] = u;"
        variables = f"    {words}\n" if words else ""
        body = "\n        ".join(part for part in (seed, call, capture) if part)
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
{variables}{declaration}    always_ff @(posedge src_clk) begin
        p <= p_i; t <= t_i; u <= u_i;
    end
    always_ff @(posedge dst_clk) begin
        {body}
    end
endmodule
"""


def cases():
    return (Sample(site) for site in SITES)
