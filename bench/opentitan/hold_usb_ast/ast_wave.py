"""Measure validity, reset release and captured values in Icarus dumps."""

import hashlib
import re
from collections import defaultdict
from itertools import pairwise

from bench.opentitan.hold_usb_idle.usb_idle import require

RAW = {"rst_ni", "clk_aon_i", "clk_main_i", "clk_io_i", "clk_usb_i", "vbus"}
CLOCKS = {"clk_main_i": 3, "clk_io_i": 2, "clk_usb_i": 1}
BUFFERS = {"clk_main_i": "buffered_main", "clk_io_i": "buffered_io", "clk_usb_i": "buffered_usb"}


def signals(path):
    names = set()
    with path.open() as f:
        for line in f:
            if line.startswith("$enddefinitions"):
                break
            if line.startswith("$var "):
                names.add(line.split()[4])
    return names


def updates(path, names):
    # Retain X/Z and use identifiers only inside a single dump.
    header, marker, body = path.read_text().partition("$enddefinitions $end")
    require(marker and re.findall(r"\$timescale\s+(\S+)\s+\$end", header) == ["1ps"], str(path))
    ids = {}
    for line in header.splitlines():
        if line.startswith("$var "):
            key, name = line.split()[3:5]
            if name in names:
                require(key not in ids and name not in ids.values(), f"Aliased {name} in {path}")
                ids[key] = name
    require(set(ids.values()) == names, f"Missing signals in {path}")
    previous = -1
    for block in re.split(r"^#", body, flags=re.MULTILINE)[1:]:
        stamp, *lines = block.splitlines()
        t = int(stamp)
        require(t > previous, f"Disordered timestamps in {path}")
        previous = t
        delta = {}
        for line in lines:
            if line and not line.startswith("$"):
                bits, key = line[1:].split() if line.startswith("b") else (line[0], line[1:])
                if key in ids:
                    require(ids[key] not in delta, f"Ambiguous update of {ids[key]} at {t}")
                    delta[ids[key]] = bits
        yield t, delta


def signature(path, names):
    digest = hashlib.sha256()
    for t, delta in updates(path, names):
        if delta:
            digest.update(f"{t} {sorted(delta.items())}\n".encode())
    return digest.hexdigest()


def relation(same_inputs, same_trace, old_valid, new_valid):
    require(same_inputs, "External clock, reset or VBUS schedule changed")
    require(same_trace == (old_valid == new_valid), "Unexpected trace or validity difference")
    return "same" if same_trace else ("forced_low" if new_valid else "forced_high")


def check_valid(domain, edges, valid, t):
    # The request is monotonic in these boots, even during a raw clock stop.
    require(valid == (edges >= 2), f"{domain} validity at {t} ps after {edges} edges")


def rise(old, new, pin):
    return old.get(pin) == 0 and new[pin] == 1


def check_por(aon_edges, pad, reset):
    require(len(aon_edges) >= 5 and pad == aon_edges[2] + 2_501_146, "External POR schedule changed")
    require(reset == aon_edges[4], "AST POR did not release on the second AON rise")


def check_sample(old, new, t):
    usb, system = (rise(old, new, key) for key in ("clk_usb", "clk_sys"))
    require(not (usb and system), f"Coincident edges at {t} ps")
    require(usb or old["link_q"] == new["link_q"], f"Off-edge source change at {t} ps")
    pair = old["first_q"], old["second_q"]
    if system:
        pair = (old["link_q"], old["first_q"]) if new["rst_sys_n"] else (0, 0)
    require((new["first_q"], new["second_q"]) == pair, f"FF1/FF2 mismatch at {t} ps")


def measure(path, timed=False):
    """Use absolute picoseconds. The timed oscillator phase is independent of the ideal replay."""
    names = RAW | {"clk_fast", "clk_usb", "clk_sys", "pwrmgr_ast_req_o", "pwrmgr_ast_rsp_i", "slow_state",
                   "fast_state", "roots", "clk_status", "observing", "rst_sys_src_n", "rst_usb_n", "rst_sys_n",
                   "fetch_en_o", "quiet", "power", "link_q", "first_q", "second_q"}
    if timed:
        names.add("por_ni")
    else:
        names.update(BUFFERS.values())
    clocks = set(CLOCKS) | {"clk_aon_i", "clk_fast", "clk_usb", "clk_sys"}
    edges, markers = defaultdict(list), {}
    bus, windows, samples = [], [], []
    active_start = "por_ni" if timed else "rst_ni"
    state = {}
    previous = None
    changes = []
    u = s = 0
    last = -1
    for t, delta in updates(path, names):
        last = t
        if not delta:
            continue
        old = state.copy()
        state.update({k: None if set(v) - {"0", "1"} else int(v, 2) for k, v in delta.items()})
        require(state.keys() == names, f"Incomplete initialization in {path}")
        if timed and state["rst_ni"] is None:
            markers.setdefault("initial_x_start", t)
        elif "initial_x_start" in markers:
            markers.setdefault("initial_x_end", t)
        for key in clocks:
            if rise(old, state, key):
                edges[key].append(t)
        for key in (active_start, "rst_usb_n", "rst_sys_n", "clk_status", "observing"):
            if rise(old, state, key):
                require(key not in markers, f"Repeated {key} rise")
                markers[key] = t
        if active_start not in markers:
            continue
        require(None not in state.values(), f"Unknown signal at {t} ps in {path}")
        if not timed:
            for raw, buffered in BUFFERS.items():
                require(state[raw] == state[buffered], f"Unexpected {buffered} value at {t} ps")
        if timed and rise(old, state, "rst_ni"):
            markers["reset"] = t
        if state["rst_sys_src_n"] & 2:
            markers.setdefault("source", t)
        if state["pwrmgr_ast_req_o"] & 7:
            markers.setdefault("request", t)
        if "request" in markers:
            require(state["pwrmgr_ast_req_o"] & 7 == 7, f"Non-monotonic clock request at {t}")
        for key, bit in CLOCKS.items():
            valid = (state["pwrmgr_ast_rsp_i"] >> bit) & 1
            check_valid(key, len(edges[key]), valid, t)
            if valid:
                markers.setdefault(key + "_valid", t)
        if timed:
            require((state["pwrmgr_ast_rsp_i"] & 1) == state["rst_ni"], f"Unexpected main power at {t}")
            check_valid("AON", len(edges["clk_aon_i"]), state["pwrmgr_ast_rsp_i"] >> 4, t)
        if not state["observing"]:
            continue
        if timed:
            require(state["clk_usb"] == state["clk_usb_i"] and state["clk_sys"] == state["clk_fast"],
                    f"Blocked device clock at {t} ps")
        check_sample(old, state, t)
        if rise(old, state, "clk_usb"):
            u += 1
            if state["vbus"]:
                bus.append(u)
            samples.append((state["power"], state["link_q"]))
        if old["link_q"] != state["link_q"]:
            changes.append(t)
        if rise(old, state, "clk_sys"):
            s += 1
            if previous is not None and changes:
                windows.append((previous, "|".join(map(str, changes)), t, u,
                                old["first_q"], state["first_q"], state["second_q"]))
            previous = t if state["rst_sys_n"] else None
            changes.clear()

    require("observing" in markers, f"Missing observation in {path}")
    span = 500_000 if timed else 4_800_000
    require(last == markers["observing"] + span, f"Truncated window in {path}")
    result = {"slow": state["slow_state"], "fast": state["fast_state"], "passed_u": u, "passed_s": s}
    if not timed:
        result.update(final_usb_valid=(state["pwrmgr_ast_rsp_i"] >> 1) & 1, roots=f"{state['roots']:05b}")
        return result, markers, windows

    check_por(edges["clk_aon_i"], markers["por_ni"], markers["reset"])
    require(state["roots"] == 31 and state["clk_status"] == 1 and state["quiet"] == 0, "Operating controls")
    for key, period in (("clk_aon_i", 5_000_000), ("clk_main_i", 10_000), ("clk_io_i", 10_416),
                        ("clk_usb_i", 21_112), ("clk_fast", 41_664)):
        ticks = edges[key]
        require(len(ticks) >= 2 and all(b - a == period for a, b in pairwise(ticks)),
                f"Unsupported {key} period, expected {period} ps for the pinned Icarus run")
    for key in CLOCKS:
        first, second = edges[key][:2]
        require(markers["request"] + 5_000_000 <= first < second < markers["clk_status"], f"AST delay {key}")
    require(("source" in markers) == bool(state["rst_sys_n"]), "Unexpected source reset")
    if "source" in markers:
        for key, reset in (("clk_usb_i", "rst_usb_n"), ("clk_fast", "rst_sys_n")):
            require(markers[reset] == next_edges(edges, key, markers["source"])[1], f"Leaf reset {key}")
    connected = len(bus) == 6 and state["rst_usb_n"] == 1
    require(bus == list(range(7, 7 + len(bus))), "Unexpected VBUS sampling phase")
    require(samples == [(connected and 14 <= i <= 19, connected and 15 <= i <= 20)
                        for i in range(1, u + 1)], "Unexpected power or link state")
    result.update(vbus_high=len(bus), initial_x=int("initial_x_start" in markers),
                  reset_n=f"{state['rst_usb_n']}{state['rst_sys_n']}",
                  fetch=f"{state['fetch_en_o']:04b}", capture_after_u=windows[0][3] if windows else 0,
                  changed=sum(w[4] != w[5] for w in windows), final_first=state["first_q"], final_second=state["second_q"])
    return result, markers, windows


def next_edges(edges, key, t):
    values = [v for v in edges[key] if v > t]
    require(len(values) >= 2, f"Missing {key} edges after {t} ps")
    return values
