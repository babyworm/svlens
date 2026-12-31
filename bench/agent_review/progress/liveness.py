"""Generate clock-fair consumption labels from the two-clock mailbox RTL."""

import argparse
from collections import defaultdict
from functools import cache
from itertools import product
import json
from pathlib import Path
import subprocess
import tempfile

if __package__:
    from . import reference
else:
    import reference

DESIGNS = (*reference.DESIGNS, "birch_starve")
RECOVERY_GUARDS = {
    "birch_starve": "msg[0]",
    "birch_joint": "msg[0] && msg[1]",
    "birch_invert": "!msg[0]",
    "birch_registered": "grant_q",
    "birch_order": "(phase_s == sample_d)",
    "birch_choice": "(msg[0] || (msg[1] && offer))",
}
RECOVERY_DESIGNS = tuple(RECOVERY_GUARDS)
STIMULI = tuple(product((0, 1), repeat=4))  # offer, msg[0], msg[1], allow


def truth_table(mask, pins):
    """Build a receiver guard indexed by pins from most to least significant."""
    size = 1 << len(pins)
    if not 0 <= mask < (1 << size):
        raise ValueError(mask)
    terms = [f"1'b{(mask >> i) & 1}" for i in range(size)]
    for pin in reversed(pins):
        terms = [f"({pin} ? {hi} : {lo})" for lo, hi in zip(terms[::2], terms[1::2])]
    return terms[0]


def design(name):
    if name.startswith("birch_mask"):
        guard = truth_table(int(name.removeprefix("birch_mask")), ("payload[0]", "msg[0]"))
    elif name.startswith("birch_live"):
        guard = truth_table(int(name.removeprefix("birch_live")), ("offer", "msg[1]", "msg[0]"))
    elif name in RECOVERY_GUARDS:
        guard = RECOVERY_GUARDS[name]
    else:
        return reference.design(name)
    rtl = reference.design("birch")
    if name == "birch_registered":
        rtl = reference.edit(rtl, "    assign ready", """    logic grant_q;
    always_ff @(posedge dst) grant_q <= rst_n ? msg[0] : 1'b0;
    assign ready""")
    elif name == "birch_order":
        rtl = reference.edit(rtl, "    assign ready", """    logic phase_s, sample_d;
    always_ff @(posedge src) phase_s <= rst_n ? ~phase_s : 1'b0;
    always_ff @(posedge dst) sample_d <= rst_n ? phase_s : 1'b0;
    assign ready""")
    return reference.edit(rtl, "take = allow &&", f"take = allow && {guard} &&")


def synthesize(name, rtl=None):
    top = name.split("_")[0]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "design.sv").write_text(design(name) if rtl is None else rtl)
        script = (f"read_verilog -sv design.sv; hierarchy -check -top {top}; proc; opt_clean; "
                  "techmap; aigmap; opt_clean; check -assert; write_json netlist.json")
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=60)
        return json.loads((path / "netlist.json").read_text())["modules"][top]


def transitions(netlist, *, source_event: str | tuple[str, ...] = "accept"):
    ports = {name: port["bits"] for name, port in netlist["ports"].items()}
    src, dst = ports["src"][0], ports["dst"][0]
    gates, flops = {}, []
    for cell in netlist["cells"].values():
        pins = {pin: bit for pin, (bit,) in cell["connections"].items()}
        kind = cell["type"]
        if kind == "$_DFF_P_" and pins["C"] in (src, dst):
            flops.append((pins["C"], pins["D"], pins["Q"]))
        elif kind in ("$_NOT_", "$_AND_"):
            gates[pins["Y"]] = pins["A"], pins.get("B")
        else:
            raise ValueError(f"Unexpected netlist cell or clock: {cell}")
    inputs = ports["offer"] + ports["msg"] + ports["allow"]

    def evaluate(state, stimulus):
        values: dict[int | str, int | None] = {"0": 0, "1": 1, ports["rst_n"][0]: int(state is not None)}
        values.update(zip(inputs, stimulus, strict=True))
        values.update((q, None if state is None else state[i]) for i, (_, _, q) in enumerate(flops))

        def bit(net):
            if net not in values:
                a, b = gates[net]
                x = bit(a)
                if b is None:
                    values[net] = None if x is None else x ^ 1
                else:
                    y = bit(b)
                    values[net] = 0 if 0 in (x, y) else None if None in (x, y) else 1
            return values[net]
        return bit

    # Every D pin must have a definite reset value even with all Qs and inputs unknown.
    reset = evaluate(None, [None] * len(inputs))
    initial = tuple(reset(d) for _, d, _ in flops)
    if None in initial or not initial:
        raise ValueError("Common reset does not determine the state")

    @cache
    def step(state, edge):
        clock = src if edge == "S" else dst
        event = source_event if edge == "S" else "take"
        options = []
        for stimulus in STIMULI:
            bit = evaluate(state, stimulus)
            after = tuple(bit(d) if c == clock else bit(q) for c, d, q in flops)
            # Sample related handshake outputs with the same state and inputs.
            sample = tuple(bit(ports[k][0]) for k in event) if isinstance(event, tuple) else bit(ports[event][0])
            options.append((after, stimulus[-1], sample))
        return tuple(options)
    return initial, step


def closure(seeds, successors):
    reached = set(seeds)
    todo = list(reached)
    while todo:
        for y in successors(todo.pop()):
            if y not in reached:
                reached.add(y)
                todo.append(y)
    return reached


def fair_cycles(vertices, edges, reverse):
    # Kosaraju. A strongly connected component admits a fair infinite walk
    # exactly when it contains both kinds of clock edges.
    done, order = set(), []
    for start in vertices:
        stack = [(start, False)]
        while stack:
            x, finished = stack.pop()
            if finished:
                order.append(x)
            elif x not in done:
                done.add(x)
                stack.append((x, True))
                stack.extend((y, False) for _, y in edges[x])
    fair = set()
    for start in reversed(order):
        if start in done:
            group = closure([start], lambda x: reverse[x] & done)
            done -= group
            if {e for x in group for e, y in edges[x] if y in group} == {"S", "D"}:
                fair.update(group)
    return fair


def schedule(model):
    # Merge one 130 ns cycle at half-nanosecond resolution. All rotations
    # are possible after common reset. Free clocks can pick either edge.
    times = [(t, "S") for t in range(0, 260, 20)] + [(t, "D") for t in range(1, 260, 26)]
    if model not in ("free", "periodic"):
        raise ValueError(model)
    return ["SD"] if model == "free" else [edge for _, edge in sorted(times)]


def analyze(name, model, initial, step):
    choices = schedule(model)
    starts, take = set(), set()
    edges, reverse = defaultdict(set), defaultdict(set)

    def explore(x):
        state, phase = x
        for edge in choices[phase]:
            for after, allow, event in step(state, edge):
                y = after, (phase + 1) % len(choices)
                if allow:
                    if edge == "S" and event:
                        starts.add(y)
                    if edge == "D" and event:
                        take.add(x)
                    else:
                        edges[x].add((edge, y))
                        reverse[y].add(x)
                yield y

    reachable = closure(((initial, p) for p in range(len(choices))), explore)
    if not starts:
        raise ValueError("No continuously permitted acceptance is reachable")
    # Prefix traffic is unrestricted. From acceptance, follow only edges
    # that maintain permission and leave the word unconsumed.
    pending = closure(starts, lambda x: (y for _, y in edges[x]))
    if any(event for state, p in pending if "S" in choices[p] for _, _, event in step(state, "S")):
        raise ValueError("The link can accept a second outstanding offer")
    blocked = pending - closure(take, reverse.__getitem__)
    fair = fair_cycles(pending, edges, reverse)
    status = "blocked" if blocked else "starvation" if fair else "eventual"
    return dict(design=name, clock_model=model, status=status, reachable_states=len(reachable),
                pending_states=len(pending), blocked_states=len(blocked), fair_cycle_states=len(fair))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--recovery", action="store_true", help="label the six receiver variants")
    args = parser.parse_args()
    cases = []
    for name in RECOVERY_DESIGNS if args.recovery else DESIGNS:
        initial, step = transitions(synthesize(name))
        for model in ("free", "periodic"):
            cases.append(analyze(name, model, initial, step))
    print(json.dumps(dict(progress_allow="allow", periods_ns=dict(src=10, dst=13), cases=cases), indent=2))


if __name__ == "__main__":
    main()
