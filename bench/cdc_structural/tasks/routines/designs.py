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
    "latch_gate": ("always_latch", "if (!dst_clk) s1 = x;", "n",
                   "assign g = dst_clk & s1; always_ff @(posedge g) q <= n;"),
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


# A four-stage synchronizer whose routine gets the register, or a part of it,
# as an argument: header, body and call.
SHIFT_ARGUMENTS = {
    "register": ("input logic [3:0] x, input logic d", "s <= {x[2:0], d};", "s, p"),
    "slice": ("input logic [2:0] x, input logic d", "s <= {x, d};", "s[2:0], p"),
    "next": ("input logic [3:0] x", "s <= x;", "{s[2:0], p}"),
    "data": ("input logic d", "s <= {s[2:0], d};", "p"),
}


def shift(site=None, form=None, tail="assign q = s[3];"):
    if site:
        ports, body, args = SHIFT_ARGUMENTS[site]
        head, end, _ = FORMS[form]
        routine, run = f"{head} step({ports}); {body} {end}", f"step({args});"
    else:
        routine, run = "", "s <= {s[2:0], p};"
    return f"""module top(input logic src_clk, dst_clk, p_i, output logic q);
    logic p; logic [3:0] s;
    always_ff @(posedge src_clk) p <= p_i;
    {routine}
    always_ff @(posedge dst_clk) {run}
    {tail}
endmodule
"""


# Where a function that also captures t in m can be called, other than as a
# statement or an argument of one.
WRITING_PLACES = {
    "nonblocking": "r <= f(p, t);",
    "condition": "if (f(p, t)) r <= n;",
    "ternary": "r <= f(p, t) ? n : r;",
    "case": "case (f(p, t)) 1: r <= n; default: ; endcase",
    "case_item": "case (1'b1) f(p, t): r <= n; default: ; endcase",
    "loop_bound": "for (int i = 0; i < int'(f(p, t)); i++) r <= n;",
    "repeat": "repeat (f(p, t)) r <= n;",
    "assertion": "assert (f(p, t));",
    "display": '$display("%b", f(p, t));',
    "index": "w[f(p, t)] <= n;",
    "local": "begin automatic logic v = f(p, t); r <= v; end",
    "concatenation": "{r, w[0]} <= {n, f(p, t)};",
}


def writing_place(site, blocking=False):
    return f"""module top(input logic src_clk, dst_clk, p_i, t_i, output logic q, r);
    logic p, t, m, n; logic [1:0] w;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
    always_ff @(posedge dst_clk) begin n <= ~n; q <= m; end
    function automatic logic f(input logic a, b); m {"=" if blocking else "<="} b; return a; endfunction
    always @(posedge dst_clk) {WRITING_PLACES[site]}
endmodule
"""


# A second writer of the register that divides or gates the clock.
SECOND_WRITERS = {
    "other_clock": "always @(posedge src_clk) g <= p;",
    "same_clock": "always @(posedge dst_clk) if (p) g <= 0;",
    "task": "task automatic load(); g <= p; endtask always @(posedge src_clk) load();",
    "concatenation": "logic h; always @(posedge src_clk) {h, g} <= {p, p};",
    "pattern_case": "always @(posedge src_clk) case (p) matches 1'b1: g <= 1; default: ; endcase",
}


# Dividers with one writer each, although another block names the same variable or the same
# register in a branch that is not there: declarations, the divider and the clock q uses.
SINGLE_WRITERS = {
    "bits": ("logic [3:0] g;", "g[0] <= ~g[0];", "always @(posedge dst_clk) g[1] <= ~g[1];", "g[0]"),
    "indexed_part": ("logic [3:0] g;", "g[0] <= ~g[0];", "always @(posedge dst_clk) g[1+:3] <= g[3:1] + 1;", "g[0]"),
    "loop": ("logic [3:0] g;", "g[0] <= ~g[0];",
             "always @(posedge dst_clk) for (int i = 1; i < 4; i++) g[i] <= g[i] ^ g[i-1];", "g[0]"),
    "no_pass": ("logic [0:0] g;", "g[0] <= ~g[0];",
                "always @(posedge dst_clk) for (int i = 1; i < $bits(g); i++) g[i] <= g[i-1];", "g[0]"),
    "outer_counter": ("logic [3:0] g; integer i;", "g[0] <= ~g[0];",
                      "always @(posedge dst_clk) for (i = 1; i < 4; i = i + 1) g[i] <= g[i] ^ g[i-1];", "g[0]"),
    "guarded_loop": ("logic [3:0] g;", "g[0] <= ~g[0];",
                     "always @(posedge dst_clk) for (int i = 0; i < 4; i++) if (i != 0) g[i] <= g[i-1];", "g[0]"),
    "nested_loop": ("logic [3:0] g;", "g[0] <= ~g[0];",
                    "always @(posedge dst_clk) for (int i = 1; i < 3; i++) for (int j = 0; j < 2; j++) g[i+j] <= p;",
                    "g[0]"),
    "dead_case": ("logic g; localparam E = 0;", "g <= ~g;",
                  "always @(posedge src_clk) case (E) 1: g <= p; default: ; endcase", "g"),
    "packed_member": ("struct packed {logic [3:0] a, b;} g;", "g.a[0] <= ~g.a[0];",
                      "always @(posedge dst_clk) g.b[1:0] <= g.b[1:0] + 1;", "g.a[0]"),
    "unpacked_member": ("struct {logic [3:0] a, b;} g;", "g.a[0] <= ~g.a[0];",
                        "always @(posedge dst_clk) g.b[1:0] <= g.b[1:0] + 1;", "g.a[0]"),
    "beside_call": ("logic [3:0] g; function automatic void look(input logic a); assert (a); endfunction",
                    "g[0] <= ~g[0];",
                    "always @(posedge dst_clk) begin look(p); for (int i = 1; i < 4; i++) g[i] <= g[i-1]; end", "g[0]"),
    "task_slice": ("logic [3:0] g; function automatic void set(input logic a); g[3:1] = {3{a}}; endfunction",
                   "g[0] <= ~g[0];", "always_comb set(p);", "g[0]"),
    "continue": ("logic [3:0] g;", "g[0] <= ~g[0];",
                 "always @(posedge dst_clk) for (int i = 1; i < 4; i++) begin if (p) continue; g[i] <= p; end", "g[0]"),
    "read_only_ref": ("logic [3:0] g; function automatic logic look(ref int k); return k[0] & p; endfunction",
                      "g[0] <= ~g[0];",
                      "always @(posedge src_clk) for (int i = 1; i < 4; i = i + 1) g[i] <= look(i);", "g[0]"),
    "const_ref": ("logic g, h; function automatic logic same(const ref logic a); return a; endfunction",
                  "g <= ~g;", "always @(posedge dst_clk) h <= same(g);", "g"),
    "dead_branch": ("logic g;", "g <= ~g;", "if (0) always @(posedge src_clk) g <= p;", "g"),
    "dead_loop": ("logic g;", "g <= ~g;",
                  "for (genvar i = 0; i < 2; i++) if (i == 2) always @(posedge src_clk) g <= p;", "g"),
}
# The same with a second writer that does reach the bit.
SHARED_BITS = {
    # The called routine moves the counter back to the shared bit.
    "counter_condition": (("logic [3:0] g; integer i; function automatic logic back(input logic a); i = i - 1; "
                           "return a; endfunction"), "g[0] <= ~g[0];",
                          "always @(posedge src_clk) for (i = 1; i < 4; i = i + 2) if (back(p)) g[i] <= p;", "g[0]"),
    "counter_task": (("logic [3:0] g; integer i; task automatic back(input logic a); logic x; x = 1; "
                      "while (x) begin i = i - 1; x = 0; end endtask"), "g[0] <= ~g[0];",
                     "always @(posedge src_clk) for (i = 1; i < 4; i = i + 2) begin back(p); g[i] <= p; end", "g[0]"),
    "counter_reference": ("logic [3:0] g; function automatic logic back(ref int k); k = k - 1; return p; endfunction",
                          "g[0] <= ~g[0];",
                          "always @(posedge src_clk) for (int i = 1; i < 4; i = i + 2) if (back(i)) g[i] <= p;",
                          "g[0]"),
    "narrow_argument": ("logic [3:0] g; function automatic void low(input logic [1:0] v); g = v; endfunction",
                        "g[3] <= ~g[3];", "always @(posedge dst_clk) low(g);", "g[3]"),
    "moving_window": ("logic [3:0] g; function automatic void move(input logic [1:0] n); g = g[n +: 4]; endfunction",
                      "g[0] <= ~g[0];", "always @(posedge dst_clk) move({p, p});", "g[0]"),
    "fixed_window": ("logic [3:0] g; function automatic void move(); g = g[1 +: 4]; endfunction",
                     "g[0] <= ~g[0];", "always @(posedge dst_clk) move();", "g[0]"),
    "rounded_argument": ("logic [31:0] g; function automatic void copy(input shortreal v); g = v; endfunction",
                         "g[0] <= ~g[0];", "always @(posedge dst_clk) copy(g);", "g[0]"),
    "narrow_local": ("logic [3:0] g; function automatic void low(); logic [2:0] v; v = g; g = v; endfunction",
                     "g[3] <= ~g[3];", "always @(posedge dst_clk) low();", "g[3]"),
    "indexed_part": ("logic [3:0] g;", "g[0] <= ~g[0];", "always @(posedge src_clk) g[0+:2] <= {p, p};", "g[0]"),
    "loop": ("logic [3:0] g;", "g[0] <= ~g[0];",
             "always @(posedge src_clk) for (int i = 0; i < 4; i++) g[i] <= p;", "g[0]"),
    "constant_loop": ("logic [3:0] g;", "g[0] <= ~g[0];",
                      "always @(posedge src_clk) for (int i = 0; i < 4; i++) g[i] <= 0;", "g[0]"),
    "moved_counter": ("logic [3:0] g;", "g[0] <= ~g[0];",
                      "always @(posedge src_clk) for (int i = 1; i < 4; i += 2) begin i--; g[i] <= p; end", "g[0]"),
    "index": ("logic [3:0] g;", "g[0] <= ~g[0];", "always @(posedge src_clk) g[{p, p}] <= p;", "g[0]"),
    "raw_member": ("struct packed {logic [3:0] a, b;} g;", "g.a[0] <= ~g.a[0];",
                   "always @(posedge src_clk) g[4] <= p;", "g.a[0]"),
    "opaque_task": ("logic g; task automatic t(input logic a); while (a) g = a; endtask", "g <= ~g;",
                    "always @(posedge src_clk) t(p);", "g"),
    "opaque_and_direct": ("logic [3:0] g; task automatic t(input logic a, input int n); g[n] = a; endtask",
                          "g[0] <= ~g[0];", "always @(posedge src_clk) begin t(p, 0); g[1] <= p; end", "g[0]"),
    "opaque_ref": ("logic g; task automatic t(input logic a, ref logic o); while (a) o = a; endtask", "g <= ~g;",
                   "always @(posedge src_clk) t(p, g);", "g"),
    "output_in_condition": ("logic g, h; function automatic logic f(input a, output o); o = a; return a; endfunction",
                            "g <= ~g;", "always @(posedge src_clk) if (f(p, g)) h <= p;", "g"),
    "ref_port": ("logic g;", "g <= ~g;", "drive u(src_clk, p, g);", "g"),
}


def shared_divider(parts):
    declared, divide, other, clock = parts
    return f"""module drive(input logic c, d, ref logic o); always @(posedge c) o <= d; endmodule
module top(input logic src_clk, dst_clk, p_i, output logic q);
    logic p, n; {declared}
    always_ff @(posedge src_clk) p <= p_i;
    always_ff @(posedge dst_clk) n <= ~n;
    always @(posedge dst_clk) {divide}
    {other}
    always_ff @(posedge {clock}) q <= n;
endmodule
"""


# Another module calls a function that reads the first stage; the local call reads the last one.
OUTSIDE_TAPS = {
    "index": "always_comb z = stage(3);",
    "argument": "task automatic cap(input logic v); z <= v; endtask always_ff @(posedge clk) cap(stage(3));",
}


# The same for the routine that shifts the register: the arguments, the shift, and what
# reads the first stage from outside.
OUTSIDE_SHIFTS = {
    "call": ("task automatic step(input push, a, [1:0] i); if (push) s <= {s[2:0], a}; else if (s[i]) z <= ~z; endtask",
             "step(1, d, 3);", "u.step(0, 0, 0);"),
    "static_local": ("task static step(input logic a); static logic v; v = s[0]; s <= {s[2:0], a}; endtask",
                     "step(d);", "if (u.step.v) r <= ~r;"),
    "static_argument": ("task static step(input logic [2:0] x, input logic a); s <= {x, a}; endtask",
                        "step(s[2:0], d);", "if (u.step.x[0]) r <= ~r;"),
}

# Statements beside a shift that reads and writes in one assignment. None of them takes a stage.
OBSERVERS = ('$display("%b", s);', 'if (0) $display("%b", s);', 'assert (p) else $error("%b", s);', "look(s[0]);",
             "case (0) 1: keep(s[0]); default: ; endcase", "keep(0 ? s[0] : p);")


def observed_shift(shift, observer=""):
    return f"""module top(input logic src_clk, dst_clk, p_i, output logic q);
    logic p; logic [1:0] s;
    function automatic void look(input logic a); $display("%b", a); endfunction
    logic [1:0] k; task automatic keep(input logic a); while (a) k[0] <= a; endtask
    always_ff @(posedge src_clk) p <= p_i;
    always @(posedge dst_clk) begin {shift} {observer} end
endmodule
"""


# A function writes its first argument by reference, and another one only its own local.
def ref_argument(value):
    return f"""module top(input logic src_clk, dst_clk, t_i, u_i, output logic q, r);
    logic t, u, crc;
    always_ff @(posedge src_clk) begin t <= t_i; u <= u_i; end
    function automatic logic step(ref logic a, input logic d); a = a ^ d; return a; endfunction
    function automatic logic peek(input logic d); logic l; l = 0; return step(l, d); endfunction
    task automatic cap(input logic x); q <= x; endtask
    always @(posedge dst_clk) begin cap({value}); r <= crc; end
endmodule
"""


def outside_shift(site):
    routine, local, tap = OUTSIDE_SHIFTS[site]
    return f"""module sync(input logic clk, d, output logic q, z);
    logic [3:0] s;
    assign q = s[3];
    {routine}
    always @(posedge clk) {local}
endmodule
module top(input logic src_clk, dst_clk, p_i, output logic q, z, r);
    logic p;
    always_ff @(posedge src_clk) p <= p_i;
    sync u(dst_clk, p, q, z);
    always @(posedge dst_clk) {tap}
endmodule
"""


def outside_tap(site):
    return f"""module sync(input logic clk, d, output logic q, z);
    logic [3:0] s;
    always_ff @(posedge clk) s <= {{s[2:0], d}};
    assign q = s[3];
    function automatic logic stage(input logic [1:0] i); return s[i]; endfunction
    {OUTSIDE_TAPS[site]}
endmodule
module top(input logic src_clk, dst_clk, p_i, output logic q, z, r);
    logic p;
    always_ff @(posedge src_clk) p <= p_i;
    sync u(dst_clk, p, q, z);
    always_ff @(posedge dst_clk) r <= u.stage(0);
endmodule
"""


# Values and writes that svlens loses because the call leaves the module or its routine, and
# the notice for each: declarations, the statement on dst_clk, and the kind.
LOST_OUTSIDE = {
    "package_nested": ("", "r <= pk::outer(t); q <= pk::v;", "unsupported"),
    "interface_nested": ("ifc i(src_clk, t_i);", "r <= i.outer(t); q <= i.d;", "unsupported"),
    "interface_value": ("ifc i(src_clk, t_i);", "q <= i.get();", "unsupported"),
    "static_local": ("function automatic logic get(); return step.v; endfunction", "step(t); q <= get();",
                     "local_value"),
    "static_local_blocking": ("function automatic logic get(); return step.v; endfunction", "step(t); q = get();",
                              "local_value"),
    "static_formal": ("", "step(t); q <= step.x;", "local_value"),
    "interface_argument": ("ifc i(src_clk, t_i); task automatic cap(input logic x); q <= x; endtask", "cap(i.get());",
                           "unsupported"),
    "interface_output": ("ifc i(src_clk, t_i); task automatic fetch(output logic o); o = i.get(); endtask",
                         "fetch(q);", "unsupported"),
    "static_output": ("task automatic fetch(output logic o); o = step.v; endtask", "step(t); fetch(q);",
                      "local_value"),
    # Only the inner call has a row: its caller writes nothing but its own arguments.
    "own_ref": ("", "r <= pk::smaller(t, r);", "unsupported"),
    # A system call only has its output when it is the whole statement.
    "cast_condition": ("enum logic [1:0] {A, B} e;", "if (!$cast(e, {1'b0, t})) ;", "unsupported"),
    "cast_value": ("enum logic [1:0] {A, B} e;", "r <= $cast(e, {1'b0, t});", "unsupported"),
    "cast_argument": ("enum logic [1:0] {A, B} e; task automatic cap(input logic x); q <= x; endtask",
                      "cap($cast(e, {1'b0, t}));", "unsupported"),
    "method": ("class C; function void wr(input logic b); q <= b; endfunction endclass C c = new;", "c.wr(t);",
               "unsupported"),
    "method_ref": ("class C; function void wr(ref logic o, input logic b); o = b; endfunction endclass C c = new;",
                   "c.wr(q, t);", "unsupported"),
    "method_value": ("class C; function logic wr(input logic b); q <= b; return b; endfunction endclass C c = new;",
                     "r <= c.wr(t);", "unsupported"),
    "method_output": (("class C; function logic wr(output logic o, input logic b); o = b; return 1; endfunction "
                       "endclass C c = new;"), "if (c.wr(q, t)) ;", "unsupported"),
    "extern": ("", "x.wr(t);", "unsupported"),
    "exported": ("user #(1) u(dst_clk, t, y);", "", "unsupported"),
    "checker": ("chk u(dst_clk, t, q);", "", "checker"),
    "checker_nested": ("wrap u(dst_clk, t, q);", "", "checker"),
    "checker_in_checker": (("checker low(logic v); always_ff @(posedge dst_clk) q <= v; endchecker "
                            "checker high(logic v); low k(v); endchecker high u(t);"), "", "checker"),
    "checker_bits": ("logic a, b; pair u(dst_clk, {t, t}, {a, b});", "", "checker"),
    "checker_call": (("function automatic void set(input logic v); q <= v; endfunction "
                      "checker low(logic v); always_ff @(posedge dst_clk) set(v); endchecker low u(t);"), "",
                     "checker"),
}
# Nothing is lost here: the statement on dst_clk.
NOTHING_LOST = {
    "size": "r <= $bits(f(t));",
    "parameter": "r <= j.parity(t);",
    "interface_output": "j.take(q);",
    "dead_case": "case (1) 0: r <= f(t); default: r <= t; endcase",
    "dead_choice": "r <= 0 ? f(t) : t;",
    "dead_branch": "if (0) r <= f(t);",
    "assertion": "assert (!j.get());",
    "display": '$display("%b", j.get());',
    "static_write": "step(t); step.v = 1'b0;",
    "cast": "$cast(m, t);",
    "cast_dropped": "void'($cast(m, t));",
    "method_state": "k.count(t); if (k.n > 3) r <= 0;",
    "method_check": "k.check(t); r <= 0;",
}


def outside(declared, run):
    return f"""package pk;
    logic v;
    function automatic logic set(input logic b); v <= b; return b; endfunction
    function automatic logic outer(input logic b); return set(b); endfunction
    function automatic void swap(ref logic a, ref logic b); logic c; c = a; a = b; b = c; endfunction
    function automatic logic smaller(input logic a, b); if (a) swap(a, b); return a; endfunction
endpackage
interface ifc #(parameter W = 2) (input logic clk, input logic d_i);
    logic s, d;
    always_ff @(posedge clk) s <= d_i;
    function automatic logic get(); return s; endfunction
    task automatic take(output logic o); if (s) o = d; else o = 0; endtask
    function automatic logic parity(input logic b); return b ^ W[0]; endfunction
    function automatic logic set(input logic b); d <= b; return b; endfunction
    function automatic logic outer(input logic b); return set(b); endfunction
endinterface
interface ext; extern task wr(input logic b); modport p(export wr); endinterface
module prov(ext.p x, output logic z); task x.wr(input logic b); z <= b; endtask endmodule
interface bare; modport m(import task wr(input logic b)); modport p(export wr); endinterface
module prov2(bare.p x, output logic z); task x.wr(input logic b); z <= b; endtask endmodule
module user #(parameter C = 0) (input logic clk, t, bare.m x); if (C) always @(posedge clk) x.wr(t); endmodule
checker chk(input logic clk, input logic d, output logic o); always_ff @(posedge clk) o <= d; endchecker
checker pair(input logic clk, input logic [1:0] d, output logic [1:0] o);
    always_ff @(posedge clk) o <= d;
endchecker
checker wrap(input logic clk, input logic d, output logic o); chk c(clk, d, o); endchecker
// Neither of these drives a signal of the design.
checker inside_only(logic clk, logic d);
    logic s, h;
    chk c(clk, d, s);
    always_ff @(posedge clk) h <= d;
    assert property (@(posedge clk) s == h);
endchecker
module unused(input logic a, b, output logic s, c);
    function automatic logic add(input logic x, y, output logic co); co = x & y; return x ^ y; endfunction
    always_comb s = add(a, b, c);
endmodule
module top(input logic src_clk, dst_clk, t_i, output logic q, r);
    logic t, m, n; ext x(); prov px(x, m); bare y(); prov2 py(y, n); user uy(dst_clk, t, y);
    {declared}
    ifc j(dst_clk, t_i);
    always_ff @(posedge src_clk) t <= t_i;
    task step(input logic x); static logic v; v = x; endtask
    function automatic logic f(input logic b); m <= b; return b; endfunction
    class K; int n; function void count(input logic b); n += b; endfunction
        function void check(input logic b); if (b !== m) $error("differs"); endfunction endclass
    K k = new;
    inside_only watch(dst_clk, t);
    checker off(logic v); if (0) begin always_ff @(posedge dst_clk) m <= v; end endchecker off none(t);
    always @(posedge dst_clk) begin {run} end
endmodule
"""


def second_writer(role_site, form=None, writer=""):
    return role(role_site, form).replace("always_ff", "always").replace("always_latch", "always @*").replace(
        "endmodule", f"    {writer}\nendmodule")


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
