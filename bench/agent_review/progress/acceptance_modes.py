"""Shortest traces to each source acceptance error with and without prior errors."""

import argparse
from collections import deque
import json

if __package__:
    from . import liveness as ref, source_handshake as source
    from .reference import edit
else:
    import liveness as ref
    import source_handshake as source
    from reference import edit


MODES = ("missed_accept", "accept_without_offer", "accept_without_ready")
DESIGNS = ("birch", "birch_source_second", "birch_source_mask016", "birch_source_mask020",
           "birch_source_mask084", "birch_modes_late", "birch_modes_shortcut")


def design(name):
    if name == "birch_modes_late":
        accept = "ready && ((offer && !toggle) || (!offer && msg[0]))"
    elif name == "birch_modes_shortcut":
        accept = "ready ? ((toggle || !msg[0]) ? offer : !offer) : (offer && payload[0])"
    else:
        return source.design(name)
    return edit(source.design("birch"), "accept = ready && offer", f"accept = {accept}")


def violation(offer, ready, accept):
    if accept == (offer and ready):
        return None
    if not accept:
        return "missed_accept"
    return "accept_without_ready" if offer else "accept_without_offer"


def distances(model, initial, step, *, clean):
    choices = ref.schedule(model)
    starts = [(initial, phase) for phase in range(len(choices))]
    seen = set(starts)
    queue = deque((start, 0) for start in starts)
    first: dict[str, int] = {}
    while queue:
        (state, phase), depth = queue.popleft()
        for edge in choices[phase]:
            for inputs, (after, _, event) in zip(ref.STIMULI, step(state, edge), strict=True):
                if edge == "S":
                    mode = violation(inputs[0], *event)
                    if mode:
                        first.setdefault(mode, depth + 1)
                        if len(first) == len(MODES):
                            return first
                        # Keep the failing edge as a target, but never use
                        # its successor as part of an error-free prefix.
                        if clean:
                            continue
                nxt = after, (phase + 1) % len(choices)
                if nxt not in seen:
                    seen.add(nxt)
                    queue.append((nxt, depth + 1))
    return first


def labels(name):
    """Synthesize once, then enumerate each clock model under both prefix policies."""
    netlist = ref.synthesize(name, design(name))
    initial, step = ref.transitions(netlist, source_event=("ready", "accept"))
    for model in ("free", "periodic"):
        any_path = distances(model, initial, step, clean=False)
        clean = distances(model, initial, step, clean=True)
        modes = {m: dict(edges=any_path.get(m), clean_edges=clean.get(m)) for m in MODES}
        yield dict(design=name, clock_model=model, modes=modes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sweep", action="store_true", help="generate the 256 acceptance masks in both models")
    args = parser.parse_args()
    names = (f"birch_source_mask{i:03d}" for i in range(256)) if args.sweep else DESIGNS
    cases = [case for name in names for case in labels(name)]
    print(json.dumps(dict(source_offer="offer", return_ready="ready",
                          periods_ns=dict(src=10, dst=13), cases=cases), indent=2))


if __name__ == "__main__":
    main()
