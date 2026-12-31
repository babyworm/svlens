"""Check a concrete receiver recovery against the Yosys transition graph."""

from collections import deque

if __package__:
    from . import liveness as ref
else:
    import liveness as ref

PINS = ("birch.offer", "birch.msg[0]", "birch.msg[1]", "birch.allow")


def shortest_take(start, step, choices):
    queue = deque([(start, 0)])
    seen = {start}
    while queue:
        (state, phase), distance = queue.popleft()
        for edge in choices[phase]:
            for after, allow, event in step(state, edge):
                if not allow:
                    continue
                if edge == "D" and event:
                    return distance + 1
                y = after, (phase + 1) % len(choices)
                if y not in seen:
                    seen.add(y)
                    queue.append((y, distance + 1))
    raise ValueError("No permitted take from loop entry")


def check_recovery(name, model, live):
    """Replay the original loop and an alternate suffix from the same state."""
    trace, start, recovery = live["trace"], live["loop_start"], live["recovery"]
    loop, path = trace[start:], recovery["trace"]
    choices = ref.schedule(model)
    period = len(choices)
    if not 0 < start < len(trace) or not path or {x["edge"] for x in loop} != {"S", "D"}:
        raise ValueError("Expected a prefix, a loop advancing both clocks and a recovery")
    phases = [p for p in range(period) if all(
        x["edge"] in choices[(p + i) % period] for i, x in enumerate(trace))]
    if len(phases) != 1 or len(loop) % period:
        raise ValueError("The edge sequence must restore the clock phase")
    state, step = ref.transitions(ref.synthesize(name))

    def advance(state, x):
        inputs, edge = x["inputs"], x["edge"]
        if edge not in ("S", "D") or inputs["birch.rst_n"] != 1:
            raise ValueError("Invalid clock edge or asserted reset")
        stimulus = tuple(inputs[k] for k in PINS)
        after, allow, event = step(state, edge)[ref.STIMULI.index(stimulus)]
        if x["accept"] != (edge == "S" and event) or x["take"] != (edge == "D" and event):
            raise ValueError("Handshake disagrees with the RTL")
        return after, allow, stimulus

    pending = False
    for x in trace[:start]:
        state, allow, _ = advance(state, x)
        pending = allow and (x["accept"] or (pending and not x["take"]))
    if not pending:
        raise ValueError("No permitted acceptance is still pending")
    entry = state, (phases[0] + start) % period
    direct = None
    for i, x in enumerate(loop):
        before = state
        state, allow, stimulus = advance(state, x)
        if not allow or x["take"]:
            raise ValueError("Loop ends the obligation")
        if direct is None and x["edge"] == "D":
            options = step(before, "D")
            costs = [sum(a != b for a, b in zip(stimulus, candidate))
                     for candidate, (_, enabled, take) in zip(ref.STIMULI, options) if enabled and take]
            if costs:
                direct = i + 1, min(costs)
    if state != entry[0]:
        raise ValueError("Loop does not restore all register values")
    if direct is None:
        steps, minimum = shortest_take(entry, step, choices), None
        if "changed_inputs" in recovery:
            raise ValueError("A multi-event recovery cannot claim a direct input change")
    else:
        steps, minimum = direct
        old, new = loop[steps - 1]["inputs"], path[-1]["inputs"]
        changes = {k: new[k] for k in PINS if old[k] != new[k]}
        if path[:-1] != loop[:steps - 1] or len(changes) != minimum or recovery.get("changed_inputs") != changes:
            raise ValueError("Expected a minimum input change at the first recoverable edge")
    if len(path) != steps:
        raise ValueError("Unexpected recovery length")
    for i, x in enumerate(path):
        state, allow, _ = advance(state, x)
        if not allow or x["edge"] not in choices[(entry[1] + i) % period] or x["take"] != (i == steps - 1):
            raise ValueError("Invalid recovery edge, permission or take")
    return dict(steps=steps, min_changes=minimum)
