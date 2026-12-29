"""Ordered task argument and function effect examples."""

from dataclasses import dataclass

from bench.cdc_structural.tasks.bindings.actuals.designs import PICK, STORE

COPY = "q <= x; snapshot <= y;"
STATE = "q <= x; snapshot <= saved;"
TAKE = "function automatic logic take_old(input logic x, y); saved = y; take_old = x; endfunction"
PEEK = "function automatic logic peek(input logic ignored); peek = saved; endfunction"
PROXY = "function automatic logic proxy(input logic a); proxy = peek(a); endfunction"
SWAP = "function automatic logic exchange(input logic a); exchange = saved; saved = a; endfunction"
STAMP = "function automatic logic stamp(input logic a); saved = a; stamp = 1'b0; endfunction"


def design(statements, *functions, body=COPY):
    helpers = "\n    ".join(functions)
    steps = statements.replace("; ", ";\n        ")
    return f"""module top(input logic src_clk, dst_clk, p_i, t_i, output logic q, snapshot);
    logic p, t, saved, side, first, second;
    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
    {helpers}
    task automatic receive(input logic x, y);
        {body}
    endtask
    always_ff @(posedge dst_clk) begin
        {steps}
    end
endmodule
"""


def designs():
    yield "captured_plain", design("saved = t; receive(saved, saved);", body="saved = p; " + COPY)
    yield "captured_explicit", design("saved = t; first = take_old(saved, p); receive(first, saved);", TAKE)
    yield "captured_hidden_read", design("saved = t; receive(peek(p), p);", PEEK, body="saved = p; " + STATE)
    yield (
        "read_only_nested_sites",
        design(
            "saved = t; first = proxy(p); saved = p; second = proxy(p); receive(first, second);", PEEK, PROXY
        ),
    )

    yield (
        "read_sandwich",
        design("saved = t; first = saved; second = store(p); receive(first, saved);", STORE),
    )
    yield "late_caller_write", design("saved = t; first = store(p); receive(first, saved); saved = t;", STORE)
    yield "read_at_entry", design("saved = 1'b0; receive(store(p), t);", STORE, body="saved = t; " + STATE)
    yield (
        "two_exchanges",
        design("saved = 1'b0; first = exchange(t); second = exchange(p); receive(second, saved);", SWAP),
    )

    yield "ignored_nested_call", design("saved = t; receive(pick(t, stamp(p)), t);", PICK, STAMP, body=STATE)
    wrapper = "function automatic logic wrap(input logic a); wrap = stamp(a); endfunction"
    yield (
        "wrapped_write",
        design("saved = t; receive(wrap(p), t);", STAMP, wrapper, body="q <= saved; snapshot <= y;"),
    )
    record = "function automatic logic record(input logic a); side = a; record = 1'b0; endfunction"
    yield (
        "independent_writes",
        design(
            "saved = t; side = p; receive(stamp(p), record(t));",
            STAMP,
            record,
            body="q <= saved; snapshot <= side;",
        ),
    )
    yield "task_twice_plain", design("receive(p, t); receive(t, p);")

    # Separate blocking statements give two known schedules for each probe.
    yield (
        "nested_read_first",
        design(
            "saved = t; first = saved; second = store(p); receive(pick(first, second), t);",
            PICK,
            STORE,
            body=STATE,
        ),
    )
    yield (
        "nested_write_first",
        design(
            "saved = t; second = store(p); first = saved; receive(pick(first, second), t);",
            PICK,
            STORE,
            body=STATE,
        ),
    )
    yield (
        "exchange_pt",
        design("saved = p ^ t; first = exchange(p); second = exchange(t); receive(first, second);", SWAP),
    )
    yield (
        "exchange_tp",
        design("saved = p ^ t; second = exchange(t); first = exchange(p); receive(first, second);", SWAP),
    )


def control_designs():
    yield "exchange_alias", design("saved = p; first = t; first = exchange(first); receive(first, saved);", SWAP)
    yield "read_live_wire", design("saved = t; saved = p; first = saved; receive(first, saved);")
    yield (
        "reuse_first_read",
        design("saved = t; first = proxy(p); saved = p; receive(first, first);", PEEK, PROXY),
    )
    yield (
        "write_before_receive",
        design("saved = t; first = store(p); saved = t; receive(first, saved);", STORE),
    )
    yield (
        "reverse_exchanges",
        design("saved = 1'b0; first = exchange(p); second = exchange(t); receive(second, saved);", SWAP),
    )
    pure = "function automatic logic stamp(input logic a); stamp = 1'b0; endfunction"
    yield "ignored_pure_call", design("saved = t; receive(pick(t, stamp(p)), t);", PICK, pure, body=STATE)
    yield "keep_first_schedule", design("receive(p, t);")


@dataclass(frozen=True)
class OrderProbe:
    name: str
    rtl: str
    schedules: tuple[str, str]


def order_probes():
    """No unique reference pairs are assigned to these argument lists."""
    yield OrderProbe(
        "nested_unsequenced",
        design("saved = t; receive(pick(saved, store(p)), t);", PICK, STORE, body=STATE),
        ("nested_read_first", "nested_write_first"),
    )
    yield OrderProbe(
        "exchange_unsequenced",
        design("saved = p ^ t; receive(exchange(p), exchange(t));", SWAP),
        ("exchange_pt", "exchange_tp"),
    )
