"""Automatic tasks with live references, saved input copies and explicit inlined counterparts."""

from bench.cdc_structural.tasks.bindings.check_labels import Task


def designs():
    copy = "q <= r; snapshot <= l;"
    direct = "q <= p; snapshot <= t;"
    both = "ref logic r, ref logic l"
    const = "const ref logic r, const ref logic l"
    mixed = "const ref logic r, input logic l"
    yield "constant", Task(copy, const), direct
    yield "mutable", Task(copy, both), direct
    yield "swapped", Task(copy, mixed, "t, p"), "q <= t; snapshot <= p;"
    yield "two_names", Task(copy, both, "t, t"), "q <= t; snapshot <= t;"
    yield "discard", Task("q <= l; snapshot <= l;", mixed), "q <= t; snapshot <= t;"
    yield "logic", Task("q <= r ^ l; snapshot <= ~r;", const), "q <= p ^ t; snapshot <= ~p;"
    yield "select", Task("q <= l ? r : 1'b0; snapshot <= l;", both), "q <= t ? p : 1'b0; snapshot <= t;"
    yield "copy_first", Task("l = 1'b0; " + copy, mixed, "p, p"), "q <= p; snapshot <= 1'b0;"
    take = "task automatic take(const ref logic x); q <= x; endtask"
    yield "forward", Task("take(l); snapshot <= r;", const, helper=take), "q <= t; snapshot <= p;"
    yield "local", Task("logic v; v = r; take(v); snapshot <= l;", mixed, helper=take), direct
    fn = "function automatic logic flip(const ref logic x); flip = ~x; endfunction"
    yield "function", Task("q <= flip(r); snapshot <= l;", mixed, helper=fn), "q <= ~p; snapshot <= t;"
    yield "function_arg", Task(copy, "input logic r, ref logic l", "flip(t), p", fn), "q <= ~t; snapshot <= p;"


def live():
    # Three ways to see an update through another name, then an input-copy contrast.
    for name, mode in (("live_const", "const ref"), ("live_ref", "ref"), ("copy", "input")):
        yield name, Task("saved = l; q <= r; snapshot <= saved;", mode + " logic r, input logic l", "saved, t"), (
            "q <= p; snapshot <= t;" if mode == "input" else "q <= t; snapshot <= t;"
        )
    yield "before", Task(
        "snapshot <= r; saved = l; q <= r;", "ref logic r, input logic l", "saved, t"
    ), "q <= t; snapshot <= p;"
    yield "write_ref", Task(
        "r = l; q <= r; snapshot <= saved;", "ref logic r, input logic l", "saved, t"
    ), "q <= t; snapshot <= t;"
    yield "two_refs", Task(
        "snapshot <= r; l = t; q <= r;", "const ref logic r, ref logic l", "saved, saved"
    ), "q <= t; snapshot <= p;"


def samples(items, *, shared=False, inline=False):
    for name, task, equivalent in items:
        rtl = task.render()
        if inline:
            rtl = rtl.split("    logic p, t;")[0] + (
                "    logic p, t;\n"
                "    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end\n"
                f"    always_ff @(posedge dst_clk) begin {equivalent} end\n"
                "endmodule\n"
            )
        elif shared and "saved" in rtl:
            local = name.startswith("block_")
            if not local:
                rtl = rtl.replace("logic p, t;", "logic p, t, saved;")
            decl = "logic saved; " if local else ""
            rtl = rtl.replace(") receive(", f") begin {decl}saved = p; receive(")
            rtl = rtl.replace(");\nendmodule", "); end\nendmodule")
        yield name, rtl


def contexts():
    for name, value, equivalent in (
        ("inner_call", "z", "q <= t; snapshot <= p;"),
        ("outer_call", "x", "q <= p; snapshot <= p;"),
    ):
        helper = f"function automatic logic choose(const ref logic x, input logic z); choose = {value}; endfunction"
        yield name, Task("q <= choose(r, choose(l, l)); snapshot <= r;", helper=helper), equivalent
    for name, source, sample in (("block_read", "saved, t", "p"), ("block_swap", "t, saved", "t")):
        yield name, Task(
            "q <= r; snapshot <= l;", "const ref logic r, const ref logic l", source
        ), f"q <= {sample}; snapshot <= {'t' if sample == 'p' else 'p'};"
    for name, body, sample in (
        ("function_before", "take = x; x = y;", "p"),
        ("function_after", "x = y; take = x;", "t"),
        ("function_xor", "x = x ^ y; take = x;", "p ^ t"),
    ):
        helper = f"function automatic logic take(ref logic x, input logic y); {body} endfunction"
        current = "p ^ t" if name == "function_xor" else "t"
        yield name, Task(
            "q <= r; snapshot <= saved;", args="take(saved, t), t", helper=helper
        ), f"q <= {sample}; snapshot <= {current};"
