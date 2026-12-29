"""Rate structural and binary influence in the 19 Earlgrey M:1 sockets."""

import argparse
import csv
from collections import Counter
from itertools import product
from pathlib import Path
from typing import NamedTuple

if __package__:
    from .arbiter_net import HERE, drive, lower, sample, sockets
else:
    from arbiter_net import HERE, drive, lower, sample, sockets


class Pin(NamedTuple):
    socket: int
    source: str
    source_bit: int
    target: str
    target_bit: int
    role: str
    label: str


def controls(n):
    return {"request": n, "mask_q": n, "ready": 1}, {
        "prefix": n, "winner": n, "grant": n, "valid": 1, "mask_next": n, "mask_d": n,
    }


def pairs(sources, targets):
    for (src, width), (dst, size) in product(sources.items(), targets.items()):
        for i, j in product(range(width), range(size)):
            yield src, i, dst, j


POINTERS = {"rptr": 2, "wptr": 2, "under_rst": 1}


def labels():
    """Enumerate every eligible pin pair from the RTL slot inventory, including absences."""
    for socket, indices, depth, _ in sockets():
        n = len(indices)
        for src, i, dst, j in pairs(*controls(n)):
            last = j - (dst == "mask_next")
            if dst == "valid":
                role = "data" if src == "request" else "none"
            elif src == "ready":
                role = "control" if dst in ("grant", "mask_d") else "none"
            elif last < 0:
                role = "none"
            else:
                # Any bit can select the fallback request vector. Only the
                # low prefix also reaches this output as a data operand.
                role = "both" if i <= last else "control"
            inert = src == "mask_q" and dst == "prefix" and j == n - 1
            label = "absent" if role == "none" else "inert" if inert else "live"
            yield Pin(socket, src, i, dst, j, role, label)
        if not depth:
            continue
        for src, i, dst, j in pairs({"mask_q": n}, {"storage_d": 212, **POINTERS}):
            active = dst == "storage_d" and j % 106 != 0
            yield Pin(socket, src, i, "req_" + dst if dst in POINTERS else dst, j,
                      "control" if active else "none", "live" if active else "absent")
        for side in ("req", "rsp"):
            for src, i, dst, j in pairs(POINTERS, {"mask_d": n}):
                yield Pin(socket, side + "_" + src, i, dst, j, "control" if side == "req" else "none",
                          "live" if side == "req" else "absent")


def priority(n, request, mask, ready):
    contenders = (request & mask) or request
    winner = contenders & -contenders
    prefix = (1 << n) - winner if winner else 0
    advance = (prefix << 1) % (1 << n)
    return {"prefix": prefix, "winner": winner, "grant": winner * ready, "valid": int(bool(request)),
            "mask_next": advance, "mask_d": (advance if ready else prefix) if request else mask}


def observed(socket, src, i, dst, j, paths, pin, changed):
    data = (pin, False) in paths
    control = (pin, True) in paths
    role = ("none", "data", "control", "both")[int(data) + 2 * int(control)]
    label = "live" if changed else "inert" if role != "none" else "absent"
    return Pin(socket, src, i, dst, j, role, label)


def socket_rows(net, socket, indices, depth, device):
    n = len(indices)
    w = net.wires
    path = f"u_sm1_{socket}."
    core = path + "gen_arb_ppc.u_reqarb."
    main = core + "gen_normal_case."
    req = [w["valid"][i] for i in indices]
    mask = w[main + "mask"]
    ready = w[core + "ready_i"]
    sources = {"request": req, "mask_q": mask, "ready": ready}
    targets = {
        "prefix": w[main + "ppc_out"], "winner": w[main + "winner"],
        "grant": [w["ready"][i] for i in indices], "valid": w[core + "valid_o"],
        "mask_next": w[main + "mask_next"], "mask_d": net.d(mask),
    }
    inputs = req + mask + ready
    reach = net.cone(inputs)
    for signals in targets.values():
        for bit in signals:
            assert all(pin in inputs for pin, _ in reach(bit))
    table = {}
    for state in range(1 << len(inputs)):
        read = net.evaluate(drive(inputs, state))
        row = {k: sample(read, pins) for k, pins in targets.items()}
        assert row == priority(n, state % (1 << n), (state >> n) % (1 << n), state >> (2 * n))
        table[state] = row
    for src, i, dst, j in pairs(*controls(n)):
        pin = sources[src][i]
        flip = 1 << inputs.index(pin)
        changed = any((row[dst] ^ table[s ^ flip][dst]) & (1 << j) for s, row in table.items())
        yield observed(socket, src, i, dst, j, reach(targets[dst][j]), pin, changed)
    if depth:
        yield from fifo_rows(net, socket, path, indices, req, mask, ready, device)
    else:
        assert net.cone()(ready[0]) == {(w["device_ready"][device], False)}


def fifo_rows(net, socket, path, indices, req, mask, ready, device):
    w = net.wires
    fifo = path + "u_devicefifo.reqfifo.gen_normal_fifo."
    response = path + "u_devicefifo.rspfifo.gen_normal_fifo."
    controls = {side + "_" + key: w[base + ("fifo_" if key != "under_rst" else "") + key]
                for side, base in (("req", fifo), ("rsp", response)) for key in POINTERS}
    rp, wp, reset = (controls["req_" + key] for key in POINTERS)
    rp_d, wp_d, reset_d = (net.d(bits) for bits in (rp, wp, reset))
    device_ready = w["device_ready"][device]
    enable = w[fifo + "fifo_incr_wptr"][0]
    pop = w[fifo + "fifo_incr_rptr"][0]
    q = w[fifo + "storage"]
    storage = net.d(q)
    mask_d = net.d(mask)
    reach = net.cone()
    leaves = set(req + rp + wp + reset)
    assert {x for x, _ in reach(enable)} == leaves
    assert {x for x, _ in reach(pop)} == set(rp + wp + reset + [device_ready])
    assert {x for x, _ in reach(ready[0])} == set(rp + wp + reset)
    # The spare D input can change when a write replaces a retained one.
    # Check both write muxes, including their selects, before any opt_dff.
    for j in (0, 106):
        assert net.drivers[q[j]][0] == "$dff"
        op, (gate, old, update) = net.inputs(storage[j])
        assert op == "$mux" and (gate, old) == (enable, q[j])
        op, (select, held, spare) = net.inputs(update)
        assert op == "$mux" and held == q[j] and reach(select) == {(wp[0], True)}
        assert not reach(spare) and net.evaluate({})(spare) == 0
        assert {x for x, _ in reach(storage[j])} == leaves | {q[j]}

    # The unbuffered host inputs and all local Q pins are independent cuts.
    state_pins = req + mask + rp + wp + reset
    table = {}
    for state in range(1 << len(state_pins)):
        values = drive(state_pins, state)
        read = net.evaluate(values)
        request, priority_q, rptr, wptr, under = (sample(read, x) for x in (req, mask, rp, wp, reset))
        accept = int(not under and wptr != (rptr ^ 2))
        write = bool(request and accept)
        assert read(ready[0]) == accept and read(enable) == write
        assert sample(read, wp_d) == (wptr + write) % 4 and sample(read, reset_d) == 0
        for downstream in (0, 1):
            pop_read = net.evaluate(values | {device_ready: downstream})
            take = downstream and not under and rptr != wptr
            assert pop_read(pop) == take and sample(pop_read, rp_d) == (rptr + take) % 4
        table[state] = sample(read, mask_d)
        assert table[state] == priority(2, request, priority_q, accept)["mask_d"]
        for prior in (0, 1):
            held = net.evaluate(values | {q[0]: prior, q[106]: prior})
            for row in (0, 1):
                assert held(storage[106 * row]) == (0 if write and wptr % 2 == row else prior)
    for src, bits in controls.items():
        for i, pin in enumerate(bits):
            for j, out in enumerate(mask_d):
                paths = reach(out)
                if pin in state_pins:
                    flip = 1 << state_pins.index(pin)
                    change = any((v ^ table[s ^ flip]) & (1 << j) for s, v in table.items())
                else:
                    assert all(x != pin for x, _ in paths)
                    change = False
                yield observed(socket, src, i, "mask_d", j, paths, pin, change)

    # Host 0 sends zeros. Host 1 sends ones. Its inserted host ID is one.
    # Mask 2 selects host 1, and flipping either mask bit selects host 0.
    payload = w["payload"]
    data = {bit: host for host, index in enumerate(indices)
            for bit in payload[106 * index:106 * (index + 1)]}
    def value(base, m):
        return sample(net.evaluate(base | drive(mask, m)), storage)

    changed = [0, 0]
    for row in (0, 1):
        base = drive(req, 3) | drive(rp, row) | drive(wp, row) | drive(reset, 0) | drive(q, 0) | data
        selected = value(base, 2)
        assert selected == ((1 << 106) - 2) << (106 * row)
        for i in range(2):
            changed[i] |= selected ^ value(base, 2 ^ (1 << i))
    for i, pin in enumerate(mask):
        for j, bit in enumerate(storage):
            yield observed(socket, "mask_q", i, "storage_d", j, reach(bit), pin, changed[i] & (1 << j))
        for key in POINTERS:
            for j, bit in enumerate(net.d(controls["req_" + key])):
                paths = reach(bit)
                assert all(x != pin for x, _ in paths)
                yield observed(socket, "mask_q", i, "req_" + key, j, paths, pin, False)


def verify(net, rows):
    if not __debug__:
        raise RuntimeError("Run with Python assertions enabled")
    actual = {pin for group in sockets() for pin in socket_rows(net, *group)}
    expected = set(rows)
    if actual != expected:
        raise ValueError(f"Pin mismatch: {sorted(actual ^ expected)[:6]}")


def check_mutations(net):
    """Ensure the spare check catches independent changes to enable, input and hold."""
    group = next(s for s in sockets() if s[2])
    path = f"u_sm1_{group[0]}."
    mask = net.wires[path + "gen_arb_ppc.u_reqarb.gen_normal_case.mask"]
    q = net.wires[path + "u_devicefifo.reqfifo.gen_normal_fifo.storage"]
    _, gate, index = net.drivers[net.d(q)[0]]
    _, update, lane = net.drivers[gate["B"][index]]
    for bits, position, fault in (
        (gate["S"], 0, mask[0]),
        (update["B"], lane, mask[1]),
        (gate["A"], index, "0"),
    ):
        saved = bits[position]
        bits[position] = fault
        try:
            list(socket_rows(net, *group))
        except AssertionError:
            pass
        else:
            raise ValueError("A mutated FIFO passed the original spare checks")
        finally:
            bits[position] = saved


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkout", type=Path, default=HERE.parent / ".ot-src")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--csv", type=Path, help="Export all verified pin labels")
    parser.add_argument("--mutations", action="store_true", help="Also inject three netlist faults")
    args = parser.parse_args()
    rows = list(labels())
    net = lower(args.checkout, args.yosys)
    verify(net, rows)
    if args.mutations:
        check_mutations(net)
        print("Rejected all three temporary FIFO mutations")
    if args.csv:
        with args.csv.open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(Pin._fields)
            writer.writerows(rows)
    print(f"Verified {len(rows)} pin pairs in 19 sockets: {dict(Counter(r.label for r in rows))}")
