"""Label readiness on a later source edge after each destination take."""

from collections import defaultdict
import json

if __package__:
    from . import liveness as ref
    from .reference import edit
else:
    import liveness as ref
    from reference import edit


GUARDS = {
    "birch_return_live": "msg[0]",
    "birch_return_registered": "grant_q",
    "birch_return_allow": "allow",
    "birch_return_order": "(phase_d == sample_s)",
}
DESIGNS = ("birch", "birch_return_lost", "birch_return_sticky", *GUARDS, "birch_return_no_take")


def design(name):
    rtl = ref.design("birch")
    if name == "birch":
        return rtl
    if name == "birch_return_no_take":
        return edit(rtl, "take = allow &&", "take = 1'b0 && allow &&")
    if name in ("birch_return_lost", "birch_return_sticky"):
        ack = "1'b0" if name == "birch_return_lost" else "ret0 | receipt"
        return edit(rtl, "{ret0, receipt}", f"{{ret0, {ack}}}")
    if name.startswith("birch_return_mask"):
        guard = ref.truth_table(int(name.removeprefix("birch_return_mask")), ("toggle", "allow", "msg[0]"))
    elif name in GUARDS:
        guard = GUARDS[name]
    else:
        raise ValueError(name)
    if name == "birch_return_registered":
        rtl = edit(rtl, "    assign ready", """    logic grant_q;
    always_ff @(posedge src) grant_q <= rst_n ? msg[0] : 1'b0;
    assign ready""")
    if name == "birch_return_order":
        rtl = edit(rtl, "    assign ready", """    logic phase_d, sample_s;
    always_ff @(posedge dst) phase_d <= rst_n ? ~phase_d : 1'b0;
    always_ff @(posedge src) sample_s <= rst_n ? phase_d : 1'b0;
    assign ready""")
    return edit(rtl, "ready = toggle == ret1", f"ready = (toggle == ret1) && {guard}")


def analyze(name, model, initial, step):
    choices = ref.schedule(model)
    starts, ready = set(), set()
    edges, reverse = defaultdict(set), defaultdict(set)

    def explore(x):
        state, phase = x
        for edge in choices[phase]:
            for after, _, event in step(state, edge):
                y = after, (phase + 1) % len(choices)
                if edge == "D" and event:
                    starts.add(y)
                if edge == "S" and event:
                    ready.add(x)
                else:
                    edges[x].add((edge, y))
                    reverse[y].add(x)
                yield y

    reachable = ref.closure(((initial, p) for p in range(len(choices))), explore)
    # Each take starts after its D update. Retain all non-ready steps,
    # including later takes and steps where receiver permission is low.
    pending = ref.closure(starts, lambda x: (y for _, y in edges[x]))
    blocked = pending - ref.closure(ready, reverse.__getitem__)
    fair = ref.fair_cycles(pending, edges, reverse)
    status = "unproven" if not starts else "blocked" if blocked else "starvation" if fair else "eventual"
    return dict(design=name, clock_model=model, status=status, reachable_states=len(reachable),
                pending_states=len(pending), blocked_states=len(blocked), fair_cycle_states=len(fair))


def main():
    cases = []
    for name in DESIGNS:
        initial, step = ref.transitions(ref.synthesize(name, design(name)), source_event="ready")
        for model in ("free", "periodic"):
            cases.append(analyze(name, model, initial, step))
    print(json.dumps(dict(return_ready="ready", periods_ns=dict(src=10, dst=13), cases=cases), indent=2))


if __name__ == "__main__":
    main()
