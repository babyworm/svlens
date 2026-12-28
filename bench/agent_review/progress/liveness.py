"""Generate clock-fair consumption labels from the two-clock mailbox RTL."""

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
STIMULI = tuple(product((0, 1), repeat=4))  # offer, msg[0], msg[1], allow


def design(name):
    if name == "birch_starve":
        return reference.edit(reference.design("birch"), "take = allow &&", "take = allow && msg[0] &&")
    if name.startswith("birch_mask"):
        mask = int(name.removeprefix("birch_mask"))
        if not 0 <= mask < 16:
            raise ValueError(name)
        bits = [f"1'b{(mask >> i) & 1}" for i in range(4)]
        guard = f"(payload[0] ? (msg[0] ? {bits[3]} : {bits[2]}) : (msg[0] ? {bits[1]} : {bits[0]}))"
        return reference.edit(reference.design("birch"), "take = allow &&", f"take = allow && {guard} &&")
    return reference.design(name)


def synthesize(name):
    top = name.split("_")[0]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "design.sv").write_text(design(name))
        script = (f"read_verilog -sv design.sv; hierarchy -check -top {top}; proc; opt_clean; "
                  "techmap; aigmap; opt_clean; check -assert; write_json netlist.json")
        subprocess.run(["yosys", "-q", "-p", script], cwd=tmp, check=True, timeout=60)
        return json.loads((path / "netlist.json").read_text())["modules"][top]


def transitions(netlist):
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
        event = ports["accept" if edge == "S" else "take"][0]
        options = []
        for stimulus in STIMULI:
            bit = evaluate(state, stimulus)
            after = tuple(bit(d) if c == clock else bit(q) for c, d, q in flops)
            options.append((after, stimulus[-1], bit(event)))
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


def analyze(name, model, initial, step):
    # Merge one 130 ns cycle at half-nanosecond resolution. All rotations
    # are possible after common reset. Free clocks can pick either edge.
    times = [(t, "S") for t in range(0, 260, 20)] + [(t, "D") for t in range(1, 260, 26)]
    choices = ["SD"] if model == "free" else [edge for _, edge in sorted(times)]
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
    cases = []
    for name in DESIGNS:
        initial, step = transitions(synthesize(name))
        for model in ("free", "periodic"):
            cases.append(analyze(name, model, initial, step))
    print(json.dumps(dict(progress_allow="allow", periods_ns=dict(src=10, dst=13), cases=cases), indent=2))


if __name__ == "__main__":
    main()
