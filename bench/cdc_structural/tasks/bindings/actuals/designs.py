"""Automatic functions at task call sites, with separate effect controls."""

from bench.cdc_structural.tasks.bindings.check_labels import Task

COPY = "q <= r; snapshot <= l;"
PICK = "function automatic logic pick(input logic a, b); pick = a; endfunction"
PAIR = "pick(p, t), pick(t, p)"
SWAP = "pick(t, p), pick(p, t)"


def designs():
    yield "actual_left", Task(COPY, args="pick(p, t), t", helper=PICK)
    yield "actual_right", Task(COPY, args="p, pick(t, p)", helper=PICK)
    yield "actual_swap", Task(COPY, args=SWAP, helper=PICK)
    yield "actual_copies", Task("r = ~r; " + COPY, args="pick(p, t), pick(p, t)", helper=PICK)
    yield "actual_update", Task("snapshot <= r; r = l; q <= r;", args=PAIR, helper=PICK)
    yield "actual_unused", Task("q <= r;", args=PAIR, helper=PICK)
    zero = "function automatic logic discard(input logic a, b); discard = 1'b0; endfunction"
    yield (
        "actual_constant",
        Task("q <= r ^ l; snapshot <= r;", args="pick(p, t), discard(t, p)", helper=PICK + "\n    " + zero),
    )
    yield "actual_expr", Task(COPY, args="pick(p, t) ^ pick(t, p), pick(t, p)", helper=PICK)

    yield "nested_same_fn", Task(COPY, args="pick(pick(t, p), p), pick(pick(p, t), t)", helper=PICK)
    parity = "function automatic logic parity(input logic a, b); parity = a ^ b; endfunction"
    yield (
        "nested_discarded",
        Task(COPY, args="pick(p, parity(t, p)), pick(t, parity(p, t))", helper=PICK + "\n    " + parity),
    )
    flip = "function automatic logic flip(input logic a, b); flip = pick(b, a); endfunction"
    yield "nested_wrapper", Task(COPY, args="flip(p, t), flip(t, p)", helper=PICK + "\n    " + flip)
    yield "nested_body_fn", Task("q <= pick(l, r); snapshot <= r;", args="pick(p, t), t", helper=PICK)
    inner = "task automatic send_first(input logic a, b); q <= a; endtask"
    yield (
        "nested_task_fn",
        Task("send_first(pick(l, r), pick(r, l)); snapshot <= r;", helper=PICK + "\n    " + inner),
    )

    # GUARD marks only the selector occurrence. The companion receiver
    # still samples the original launch during a forced-selector proof.
    gate = "function automatic logic gate(input logic a, en); gate = en ? a : 1'b0; endfunction"
    functions = PICK + "\n    " + gate
    yield "actual_gate_first", Task(COPY, args="gate(p, GUARD), pick(t, p)", helper=functions, guard="t")
    yield (
        "actual_gate_last",
        Task(COPY, args="pick(p, t), gate(t, GUARD)", helper=functions, guard="p", selector="p"),
    )
    yield "actual_task_mux", Task("q <= GUARD ? r : 1'b0; snapshot <= l;", args=PAIR, helper=PICK, guard="l")
    yield (
        "actual_nested_gate",
        Task(COPY, args="pick(gate(p, GUARD), t), pick(t, p)", helper=functions, guard="t"),
    )

    pair = "function automatic logic [1:0] pack_pair(input logic a, b); pack_pair = {a,b}; endfunction"
    for name, lane in (("actual_vector", 1), ("actual_low_lane", 0)):
        yield (
            name,
            Task(
                f"q <= r[{lane}]; snapshot <= l[1];",
                "input logic [1:0] r, l",
                "pack_pair(p, t), pack_pair(t, p)",
                pair,
            ),
        )
    for name, fn in (("actual_signed", pair.replace("logic [", "logic signed [")), ("actual_unsigned", pair)):
        yield (
            name,
            Task(
                "q <= r[3] ^ l; snapshot <= r[1];",
                "input logic [3:0] r, input logic l",
                "pack_pair(p, t), pick(t, p)",
                fn + "\n    " + PICK,
            ),
        )


STORE = "function automatic logic store(input logic a); saved = a; store = ~a; endfunction"


def effect(fn, args, before, body=COPY):
    helper = f"logic saved, first, second;\n    {fn}"
    rtl = Task(body, args=args, helper=helper).render()
    call = f"receive({args});"
    if rtl.count(call) != 1:
        raise ValueError("Expected a single task call")
    return rtl.replace(call, f"begin\n        {before}\n        {call}\n    end")


def effect_designs():
    stamp = "function automatic logic stamp(input logic a); saved = a; stamp = 1'b0; endfunction"
    once = "function automatic logic once(input logic a); once = saved ? ~a : a; saved = 1'b1; endfunction"
    yield "unused_result", effect(stamp, "stamp(p), t", "saved = 1'b0;", "q <= saved; snapshot <= l;")
    yield "evaluate_once", effect(once, "once(p), t", "saved = 1'b0;", "q <= r; snapshot <= r ^ l;")
    yield (
        "evaluate_twice",
        effect(once, "first, second ^ t", "saved = 1'b0; first = once(p); second = once(p);"),
    )
    yield "store_first", effect(STORE, "first, second", "saved = t; first = store(p); second = saved;")
    yield "read_first", effect(STORE, "first, second", "saved = t; second = saved; first = store(p);")


def order_probe():
    return effect(STORE, "store(p), saved", "saved = t;")


def return_probe():
    return Task(COPY, args=SWAP, helper=PICK.replace("pick = a;", "return a;")).render()
