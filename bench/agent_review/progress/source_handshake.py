"""Derive source readiness and acceptance labels from single-slot mailbox RTL."""

from collections import deque
import json

if __package__:
    from . import liveness as ref
    from .reference import edit
else:
    import liveness as ref
    from reference import edit


# Mutate the externally visible ready and the actual acceptance independently.
BINDINGS = {
    "birch": ("toggle == ret1", "ready && offer"),
    "birch_source_early": ("(toggle == ret1) || !offer", "(toggle == ret1) && offer"),
    "birch_source_both": ("1'b1", "(toggle == ret1) && offer"),
    "birch_source_order": ("(toggle == ret1) || (!offer && accepted_q && (synced != receipt))",
                           "(toggle == ret1) && offer"),
    "birch_source_miss": ("toggle == ret1", "ready && offer && msg[0]"),
    "birch_source_second": ("toggle == ret1", "ready && offer && !toggle"),
    "birch_source_no_offer": ("toggle == ret1", "ready && (offer || msg[0])"),
    "birch_source_no_ready": ("(toggle == ret1) && msg[0]", "(toggle == ret1) && offer"),
    "birch_source_idle": ("1'b0", "ready && offer"),
    "birch_source_reject": ("toggle == ret1", "1'b0"),
}
DESIGNS = tuple(BINDINGS)


def design(name):
    rtl = ref.design("birch")
    if name.startswith("birch_source_mask"):
        mask = int(name.removeprefix("birch_source_mask"))
        expression = ref.truth_table(mask, ("ready", "offer", "msg[0]"))
        return edit(rtl, "accept = ready && offer", "accept = " + expression)
    ready, accept = BINDINGS[name]
    if name == "birch_source_order":
        rtl = edit(rtl, "    assign ready", """    logic accepted_q;
    always_ff @(posedge src) accepted_q <= rst_n ? accept : 1'b0;
    assign ready""")
    rtl = edit(rtl, "ready = toggle == ret1", f"ready = {ready}")
    return edit(rtl, "accept = ready && offer", f"accept = {accept}")


def analyze(name, model, initial, step):
    choices = ref.schedule(model)
    starts = [(initial, phase, False) for phase in range(len(choices))]
    seen = set(starts)
    queue = deque((start, 0) for start in starts)
    accepted = offered = False
    early = None
    violations: dict[str, int] = {}
    while queue:
        (state, phase, pending), depth = queue.popleft()
        for edge in choices[phase]:
            for inputs, (after, _, event) in zip(ref.STIMULI, step(state, edge), strict=True):
                if edge == "S":
                    ready, accept = event
                    offer = inputs[0]
                    accepted |= bool(accept)
                    offered |= bool(ready and offer)
                    if pending and ready and early is None:
                        early = depth + 1
                    if accept != (ready and offer):
                        failure = ("missed_accept" if not accept else
                                   "accept_without_offer" if not offer else "accept_without_ready")
                        violations.setdefault(failure, depth + 1)
                    busy = pending or accept
                else:
                    busy = pending and not event
                nxt = after, (phase + 1) % len(choices), bool(busy)
                if nxt not in seen:
                    seen.add(nxt)
                    queue.append((nxt, depth + 1))

    if len(violations) > 1 and not name.startswith("birch_source_mask"):
        raise ValueError(f"Ambiguous acceptance label for {name}: {violations}")
    shortest = min(violations.values(), default=None)
    result: dict[str, int | str | list[str] | None] = dict(
        design=name, clock_model=model, reachable_states=len(seen),
        ready="early_ready" if early else "proven" if accepted else "unproven",
        ready_edges=early, accept=next(iter(violations), "proven" if offered else "unproven"),
        accept_edges=shortest)
    if name.startswith("birch_source_mask"):
        result["accept_ties"] = sorted(k for k, length in violations.items() if length == shortest)
    return result


def main():
    cases = []
    for name in DESIGNS:
        netlist = ref.synthesize(name, design(name))
        initial, step = ref.transitions(netlist, source_event=("ready", "accept"))
        for model in ("free", "periodic"):
            cases.append(analyze(name, model, initial, step))
    print(json.dumps(dict(source_offer="offer", return_ready="ready",
                          periods_ns=dict(src=10, dst=13), cases=cases), indent=2))


if __name__ == "__main__":
    main()
