"""Read the flat, 1 ps Icarus dump produced by replay.sv."""

import re

from bench.opentitan.hold_usb_idle.usb_idle import require

WIDTH = {
    "clk_usb": 1, "clk_usb_i": 1, "clk_sys": 1, "clk_fast": 1, "observing": 1,
    "rst_usb_n": 1, "rst_sys_n": 1, "roots": 5, "clk_status": 1,
    "slow_state": 4, "fast_state": 5, "fetch_en_o": 4,
    "vbus": 1, "power": 1, "link_q": 3, "first_q": 3, "second_q": 3,
}


def frames(path, start, duration):
    header, marker, body = path.read_text().partition("$enddefinitions $end")
    require(marker and re.findall(r"\$timescale\s+(\S+)\s+\$end", header) == ["1ps"],
            f"Expected a 1 ps Icarus dump in {path}")
    require(re.findall(r"^\$scope .*", header, re.MULTILINE) == ["$scope module replay $end"],
            f"Unexpected VCD scope in {path}")
    ids = {}
    for line in header.splitlines():
        if line.startswith("$var "):
            _, _, width, key, name, *suffix = line.split()
            if name in WIDTH:
                size = WIDTH[name]
                expected = [f"[{size-1}:0]", "$end"] if size > 1 else ["$end"]
                require(int(width) == size and suffix == expected and key not in ids and name not in ids.values(),
                        f"Ambiguous VCD signal {name}")
                ids[key] = name
    require(set(ids.values()) == set(WIDTH), f"Missing VCD signals in {path}")

    state = {}
    time = -1
    for block in re.split(r"^#", body, flags=re.MULTILINE)[1:]:
        stamp, *updates = block.splitlines()
        tick, fraction = divmod(int(stamp), 1000)
        require(not fraction and tick > time, f"Unexpected VCD timestamp {stamp}")
        require(not time < start < tick, f"Missing VCD start in {path}")
        time = tick
        old = state.copy() if time >= start else {}
        seen = set()
        for line in updates:
            if not line or line.startswith("$"):
                continue
            bits, key = line[1:].split() if line.startswith("b") else (line[0], line[1:])
            if key not in ids:
                continue
            name = ids[key]
            require(len(bits) <= WIDTH[name] and name not in seen, f"Ambiguous {name} at {time}")
            seen.add(name)
            state[name] = -1 if set(bits) - {"0", "1"} else int(bits, 2)
        if time >= start:
            require(old.keys() == WIDTH.keys() and min(old.values()) >= 0 and min(state.values()) >= 0,
                    f"Unknown VCD value at {time}")
            # Icarus can write a Q update before its triggering clock at one timestamp.
            yield time - start, old, state.copy()
    require(time == start + duration, f"Incomplete VCD window in {path}")


def decode(path, row, start, duration, sys_phase):
    fixed = {
        "observing": 1, "rst_usb_n": int(row["reset_n"][0]), "rst_sys_n": int(row["reset_n"][1]),
        "roots": int(row["roots"], 2), "clk_status": int(row["status"]),
        "slow_state": int(row["slow"]), "fast_state": int(row["fast"]), "fetch_en_o": int(row["fetch"], 2),
    }
    # Check both polarities upstream of the gates, including blocked profiles.
    mode = row["name"]
    usb_runs = mode not in ("wait_main", "no_usb_edges", "stop_usb")
    raw_usb, raw_sys = [], []
    previous = None
    changes, events, windows, vbus = [], [], [], []
    for t, old, now in frames(path, start, duration):
        where = f"{path.name} +{t}"
        require(old["observing"] == (t > 0) and all(now[k] == v for k, v in fixed.items()),
                f"Wrong observation or controls in {where}")
        if t == 0:
            require(not any(old[k] for k in ("vbus", "power", "link_q", "first_q", "second_q")),
                    f"Unexpected initial state in {where}")
            require(now["clk_usb_i"] == usb_runs and now["clk_fast"] == (mode == "stop_io"),
                    f"Unexpected initial clocks in {where}")
        if old["clk_usb_i"] != now["clk_usb_i"]:
            raw_usb.append(t)
        if old["clk_fast"] != now["clk_fast"]:
            raw_sys.append(t)
        if old["vbus"] != now["vbus"]:
            vbus.append((t, now["vbus"]))
        require(now["clk_usb"] == (now["clk_usb_i"] & now["roots"] & 1) and
                now["clk_sys"] == (now["clk_fast"] & (now["roots"] >> 1) & 1),
                f"Wrong gated clock in {where}")
        usb = old["clk_usb"] < now["clk_usb"]
        sys = old["clk_sys"] < now["clk_sys"]
        require(not (usb and sys), f"Coincident edges in {where}")
        if old["link_q"] != now["link_q"]:
            changes.append(t)
        if usb:
            events.append((t, "U", now["vbus"], now["power"], now["link_q"]))
        else:
            require(all(old[k] == now[k] for k in ("power", "link_q")), f"Off-edge source update in {where}")

        pair = now["first_q"], now["second_q"]
        expected = old["first_q"], old["second_q"]
        if sys:
            expected = (old["link_q"], old["first_q"]) if now["rst_sys_n"] else (0, 0)
            events.append((t, "S", *pair))
            if previous is not None and changes:
                windows.append((previous, "|".join(map(str, changes)), t, old["first_q"], *pair))
            previous = t if now["rst_sys_n"] else None
            changes.clear()
        require(pair == expected, f"FF1/FF2 in {where} expected {expected}, observed {pair}")
    usb_edges = list(range((int(row["phase"]) - start) % 100, duration, 100)) if usb_runs else []
    sys_edges = [t for t in range((sys_phase - start) % 200, duration, 200)
                 if mode not in ("wait_main", "stop_io") and not (mode == "pause_io" and 2600 < t < 4200)]
    require(raw_usb == usb_edges and raw_sys == sys_edges, f"Wrong raw clock transitions in {path}")
    require(vbus == [(1200, 1), (1200 + 200 * int(row["high"]), 0)], f"Wrong VBUS in {path}")
    return events, windows
