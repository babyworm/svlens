"""The same register writes in automatic and static tasks and void functions."""

from dataclasses import dataclass

FORMS = {
    "task_automatic": ("task automatic", "endtask", "automatic"),
    "task_static": ("task static", "endtask", "static"),
    "void_automatic": ("function automatic void", "endfunction", "automatic"),
    "void_static": ("function static void", "endfunction", "static"),
}

# Routine body, then the launch FFs that reach q and r. The formals x and y
# carry p and t. The routine can also use the locals v and w[1:0].
BODIES = {
    "sample": ("q <= x; r <= y;", {"q": "p", "r": "t"}),
    "blocking": ("q = x; r = q & y;", {"q": "p", "r": "pt"}),
    "guard": ("if (y) q <= x;", {"q": "pt"}),
    "case": ("case (y) 1: q <= x; default: r <= x; endcase", {"q": "pt", "r": "pt"}),
    "scratch": ("v = x ^ y; q <= v;", {"q": "pt"}),
    "overwritten": ("v = x; r <= v; v = y; q <= v;", {"q": "t", "r": "p"}),
    "choice": ("if (y) v = x; else v = 0; q <= v; r <= x;", {"q": "pt", "r": "p"}),
    "lanes": ("w[0] = x; if (y) w[1] = x; else w[1] = 0; q <= w[1]; r <= w[0];", {"q": "pt", "r": "p"}),
    "arms": ("w = 0; if (y) w[0] = x; else w[1] = x; q <= w[0]; r <= w[1];", {"q": "pt", "r": "pt"}),
    # Nothing outside the call reads m, so it is a temporary and has no row.
    "module_scratch": ("m = x; q <= m; r <= y;", {"q": "p", "r": "t"}),
    "value_call": ("q <= mix(x, y); r <= x;", {"q": "pt", "r": "p"}),
    "nested": ("inner(y, x);", {"q": "t", "r": "p"}),
    # The second call replaces both nonblocking writes of the first.
    "twice": ("q <= x; r <= y;", {"q": "t", "r": "t"}),
    "output": ("o = x; r = y;", {"q": "p", "r": "t"}),
    "inout": ("r = o; o = x ^ y;", {"q": "pt"}),
}

# These read a value from before the call. A static routine returns the value
# that the previous call left, and an automatic one the type default.
STATE = {
    "delay": ("q <= v; v = x;", {"q": "p"}),
    "held": ("if (y) v = x; q <= v;", {"q": "pt"}),
    "held_lane": ("w[0] = x; if (y) w[1] = x; q <= w[1];", {"q": "pt"}),
    "held_output": ("if (y) o = x; r = y;", {"q": "pt", "r": "t"}),
    "held_initial": ("o = u; u = x;", {"q": "p"}),
    "held_result": ("q <= latch(x, y);", {"q": "pt"}),
}

PORTS = {"output": "output logic o", "inout": "inout logic o", "held_output": "output logic o",
         "held_initial": "output logic o"}


@dataclass(frozen=True)
class Sample:
    site: str
    form: str

    @property
    def name(self):
        return f"{self.site}_{self.form}"

    @property
    def expected(self):
        return {(s, dst) for dst, sources in (BODIES | STATE)[self.site][1].items() for s in sources}

    def module(self, name="top"):
        head, tail, life = FORMS[self.form]
        body = (BODIES | STATE)[self.site][0]
        port, actual = (f", {PORTS[self.site]}", ", q") if self.site in PORTS else ("", "")
        calls = "step(p, t); step(t, t);" if self.site == "twice" else f"step(p, t{actual});"
        kept = " static logic u = 0;" if self.site == "held_initial" else ""
        return f"""module {name}(input logic src_clk, dst_clk, p_i, t_i, output logic q, r);
    logic p, t, m;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
    function {life} logic mix(input logic a, b);
        logic v;
        v = a & b;
        return ~v;
    endfunction
    function {life} logic latch(input logic a, b); if (b) latch = a; endfunction
    {head} inner(input logic a, b); q <= a; r <= b; {tail}
    {head} step(input logic x, y{port});
        logic v;
        logic [1:0] w;{kept}
        {body}
    {tail}
    always @(posedge dst_clk) begin {calls} end
endmodule
"""

    @property
    def rtl(self):
        return self.module()


def cases():
    return [Sample(site, form) for site in BODIES for form in FORMS]


def state_cases():
    return [Sample(site, form) for site in STATE for form in FORMS if form.endswith("static")]


# Blocks whose role depends on more than the pairs: event, body with its
# inputs, call arguments and the logic around it. A routine that holds the
# whole body must get the same findings as the body written in the block.
ROLES = {
    "three_stages": ("always_ff @(posedge dst_clk)", "s1 <= x; s2 <= s1; s3 <= s2;", "p", "assign q = s3;"),
    "inverted_stage": ("always_ff @(posedge dst_clk)", "s1 <= x; s2 <= ~s1;", "p", "assign q = s2;"),
    "reset_release": ("always_ff @(posedge dst_clk or negedge rst_n)",
                      "if (!rst_n) begin s1 <= 0; s2 <= 0; end else begin s1 <= 1; s2 <= s1; end", "p",
                      "always_ff @(posedge dst_clk or negedge s2) if (!s2) q <= 0; else q <= n;"),
    "reset_stages": ("always_ff @(posedge dst_clk or negedge rst_n)",
                     "if (!rst_n) begin s1 <= 0; s2 <= 0; end else begin s1 <= x; s2 <= s1; end", "p",
                     "assign q = s2;"),
    "foreign_reset": ("always_ff @(posedge dst_clk or negedge t)", "if (!t) s1 <= 0; else s1 <= x;", "n",
                      "assign q = s1;"),
    "constant": ("always_ff @(posedge dst_clk)", "s1 <= 1;", "p", "assign q = s1;"),
    "divider": ("always_ff @(posedge dst_clk)", "g <= ~g;", "p", "always_ff @(posedge g) q <= n;"),
    "blocking_divider": ("always @(posedge dst_clk)", "g = ~g;", "p", "always_ff @(posedge g) q <= n;"),
    "reset_divider": ("always_ff @(posedge dst_clk or negedge rst_n)", "if (!rst_n) g <= 0; else g <= ~g;", "p",
                      "always_ff @(posedge g) q <= n;"),
    "gray": ("always_ff @(posedge dst_clk or negedge rst_n)",
             ("if (!rst_n) begin bin <= 0; code <= 0; end "
              "else begin bin <= bin + 4'd1; code <= (bin + 4'd1) ^ ((bin + 4'd1) >> 1); end"), "p",
             "logic [3:0] c1, c2; always_ff @(posedge src_clk) begin c1 <= code; c2 <= c1; end assign q = ^c2;"),
    "unreachable": ("always_ff @(posedge dst_clk or negedge rst_n)",
                    "if (!rst_n) s1 <= 0; else if (n & x) if (!n) s1 <= x;", "p", "assign q = s1;"),
}


def role(site, form=None):
    """The circuit with its body in the block, or in a routine of this form."""
    event, body, arg, around = ROLES[site]
    if form:
        head, tail, _ = FORMS[form]
        routine, run = f"{head} step(input logic x); {body} {tail}", f"step({arg});"
    else:
        routine, run = f"wire x = {arg};", body
    return f"""module top(input logic src_clk, dst_clk, rst_n, p_i, t_i, output logic q);
    logic p, t, n, g, s1, s2, s3;
    logic [3:0] bin, code;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
    always_ff @(posedge dst_clk) n <= ~n;
    {routine}
    {event} begin {run} end
    {around}
endmodule
"""


# A function that keeps static state as the only argument. Its value depends on p and t even
# when the function cannot be expanded.
ARGUMENTS = {
    "kept": "function logic f(input a, b); if (b) f = a; endfunction",
    "loop": "function logic f(input a, b); integer i; for (i = 0; i < 2; i = i + 1) f = a & b; endfunction",
    "static_local": "function automatic logic f(input a, b); static logic v; f = v; v = a ^ b; endfunction",
    "deep": "function logic f(input a, b); f = " + "(a ^ " * 9 + "b" + ")" * 9 + "; endfunction",
    "wrapped": "function logic g(input a, b); if (b) g = a; endfunction\n"
               "    function automatic logic f(input a, b); return g(a, b); endfunction",
}


# The function also captures t in m, which svlens does not report.
WRITING_ARGUMENTS = {
    "before": "function logic f(input a, b); m <= b; if (b) f = a; endfunction",
    "after": "function logic f(input a, b); if (b) f = a; m = b; endfunction",
    "in_function": "function logic g(input a); m <= a; return a; endfunction\n"
                   "    function automatic logic f(input a, b); if (b) return g(b) & a; return 0; endfunction",
    "beside_static": "function logic g(input a); return a; endfunction\n"
                     "    function automatic logic f(input a, b); logic v; if (b) v = a; m = b; "
                     "return v & g(a); endfunction",
}


def argument(function):
    return f"""module top(input logic src_clk, dst_clk, p_i, t_i, output logic q);
    logic p, t, m;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
    {function}
    task automatic step(input logic d); q <= d; endtask
    always_ff @(posedge dst_clk) step(f(p, t));
endmodule
"""
