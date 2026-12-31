"""Words written on both sides of a branch in a task, then never read."""

from dataclasses import dataclass

# Word width, task body, then the launch FFs that reach each word. The formals
# c, x and y carry p, t and u. Only the read circuits read a word in the RTL.
BODIES = {
    "rewrite": (2, "if (y) a[1:0] = {x, c}; else begin a[1:0] = 0; a[1:0] = {c, c}; end", {"a": "ptu"}),
    "whole": (4, "if (y) begin a = {x, c, x, c}; b = {4{x}}; end else begin a = 0; b = {4{c}}; end",
              {"a": "ptu", "b": "ptu"}),
    "swap": (1, "if (y) begin a[0] = x; b[0] = c; end else begin a[0] = c; b[0] = x; end", {"a": "ptu", "b": "ptu"}),
    "held": (4, "if (y) a[1:0] = {x, c}; else begin a[1:0] = 0; a[1:0] = {c, c}; end", {"a": "ptu"}),
    "lanes": (4, "if (c) begin a[1:0] = {x, y}; a[3:2] = {y, x}; end else begin a[1:0] = {y, x}; a[3:2] = 0; end",
              {"a": "ptu"}),
    "seeded": (4, "a = 0; if (c) begin a[0] = x; a[1] = y; end", {"a": "ptu"}),
    # One path leaves the word alone, so the tool fills in its earlier value.
    "hold": (4, "a = 0; if (c) a[0] = y;", {"a": "pu"}),
    "hold_whole": (2, "a = {2{x}}; if (c) a = {x, y};", {"a": "ptu"}),
    "hold_then_write": (2, "a[1] = x; if (c) a[1] = y; a[0] = x;", {"a": "ptu"}),
    "hold_case": (2, "a[1] = x; a[0] = x; case (c) 1: a[0] = y; default: b = {2{y}}; endcase", {"a": "ptu", "b": "pu"}),
    "hold_overlap": (2, "a[1] = x; a[0] = x; if (c) a[1:0] = {x, y}; else a[0] = x;", {"a": "ptu"}),
    # Helpers that write the word without reading it.
    "index": (2, "a[1] = x; b[0] = put(y, c); a[0] = x;", {"a": "ptu", "b": "u"}),
    "index_whole": (2, "a = {x, x}; b[0] = put(y, c);", {"a": "ptu", "b": "u"}),
    "ref_hold": (2, "r = {2{x}}; if (c) r = {2{y}};", {"a": "ptu"}),
    "ref_argument": (2, "a[1] = x; b[0] = fill(a, y); a[0] = x;", {"a": "tu", "b": "u"}),
    # The call consumes its own a, so only the sampled output has a path.
    "read": (2, "if (y) a[1:0] = {x, c}; else a[1:0] = 0; b <= a;", {"b": "ptu"}),
    "read_in_branch": (2, "a = 0; if (y) begin a[0] = x; a[1] = a[0]; end else a[1] = c; b <= a;", {"b": "ptu"}),
    "read_in_choice": (2, "a = {x, y}; if (c) a[0] = a[1]; b <= {2{x}};", {"b": "t"}),
    "read_ref": (2, "a = {x, y}; b[0] = peek(a);", {"b": "t"}),
}

HELPERS = """
    function automatic logic put(input logic v, n); a[n] = v; return v; endfunction
    function automatic logic fill(ref logic [1:0] r, input logic v); r = {v, v}; return v; endfunction
    function automatic logic peek(ref logic [1:0] r); return r[1]; endfunction"""


@dataclass(frozen=True)
class Sample:
    site: str

    @property
    def name(self):
        return f"unread_{self.site}"

    @property
    def expected(self):
        return {(s, dst) for dst, sources in BODIES[self.site][2].items() for s in sources}

    @property
    def rtl(self):
        width, body, _ = BODIES[self.site]
        helpers = HELPERS if width == 2 else ""
        port, actual = (", ref logic [1:0] r", ", a") if self.site == "ref_hold" else ("", "")
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i);
    logic p, t, u;
    logic [{width - 1}:0] a, b;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; u <= u_i; end{helpers}
    task automatic step(input logic c, x, y{port});
        {body}
    endtask
    always_ff @(posedge dst_clk) step(p, t, u{actual});
endmodule
"""


def cases():
    return [Sample(site) for site in BODIES]
