# SPDX-License-Identifier: MIT
"""Follow Earlgrey divider ACK through the real power-up sequence to USB status FF1 and FF2."""

import argparse
import csv
import hashlib
import subprocess
import sys
import tempfile
from bisect import bisect_left, bisect_right
from itertools import zip_longest
from pathlib import Path

HERE = Path(__file__).resolve().parent
if not __package__:
    sys.path.insert(0, str(HERE.parents[3]))

from bench.opentitan.hold_usb_ast import usb_ast as ast
from bench.opentitan.hold_usb_clocks import usb_clocks as clocks
from bench.opentitan.hold_usb_idle.usb_idle import require
from bench.opentitan.hold_usb_roots.receiver import proof

START = clocks.START
END = START + clocks.WINDOW
INPUTS = ("name", "phase", "high", "ack_at", "ack_width")


def labels():
    with (HERE / "expected.csv").open(newline="") as f:
        rows = list(csv.DictReader(f))
    require(rows and len({r["name"] for r in rows}) == len(rows), "Missing or duplicate profiles")
    return rows


def divide(io_rises, at, width):
    """Predict both IO/4 edges. Only rising edges feed the two ACK stages."""
    edges = []
    i = 3  # IO POR releases on edge 2, count on 3, first rise on 4.
    first = step = False
    while i < len(io_rises):
        t = io_rises[i]
        edges.append(t)
        # Divided POR releases on the second rise, which still samples reset.
        if len(edges) >= 5 and len(edges) % 2:
            require(t not in (at, at + width), "ACK changes on its sampling edge")
            first, step = at < t < at + width, first
        i += 1 if step else 2
    return edges


def reference(row):
    """Compute transitions from stimulus alone in the scaled time units of replay.sv."""
    at, width, phase, high = (int(row[k]) for k in ("ack_at", "ack_width", "phase", "high"))
    blocked = row["name"] == "wait_otp"
    aon = list(range(24_009, END, 24_000))
    external = aon[5] + 11
    aon_rises = aon[::2]
    por = aon_rises[bisect_right(aon_rises, external) + 37]
    # AON handshake latencies are specific to the fixed AST responses in this boot.
    request = por + 7 * 48_000
    slow = [request + 6 * 48_000]
    if not blocked:
        slow.append(slow[0] + 5 * 48_000)
    base = request - 9
    main = list(range(base + 51, END, 48))
    io = list(range(base + 50, END, 50))
    usb = list(range(base + phase + 100, END, 100))
    fast = divide(io[::2], at, width)
    sys_rises, usb_rises = fast[::2], usb[::2]

    def after(rises, t, count):
        return rises[bisect_right(rises, t) + count - 1]

    req = [after(sys_rises, t, 2) for t in slow]
    ip = after(sys_rises, req[0], 2)
    sys_en = after(sys_rises, ip, 2)
    usb_en = after(usb_rises, ip, 2)
    # A low-phase gate cannot pass the rising edge that changes its enable.
    sys_gate = fast[bisect_left(fast, after(sys_rises, sys_en, 1)):]
    usb_gate = usb[bisect_left(usb, after(usb_rises, usb_en, 1)):]
    ready = max(sys_en, usb_en)
    source = [] if blocked else [after(sys_rises, req[1], 4)]
    fetch = [] if row["name"] == "wait_rom" else [after(sys_rises, t, 6) for t in source]
    edges = {
        "rst_ni": [external], "rst_slow_ni": [por], "pwrmgr_ast_req_o": [request],
        "clk_aon_i": aon, "clk_main_i": main, "rst_fast_n": [main[2]], "clk_io_i": io,
        "clk_usb_i": usb, "clk_fast": fast, "ack": [at, at + width] if width else [],
        "slow_req_pwrup": slow, "req_pwrup": req, "pwr_clk_o": [ip],
        "clk_io_div4_peri_sw_en": [sys_rises[3]], "clk_usb_peri_sw_en": [usb_rises[3]],
        "clk_io_div4_en": [sys_en], "clk_usb_en": [usb_en], "roots": [ready],
        "clk_status": [after(sys_rises, ready, 5)], "clk_sys": sys_gate, "clk_usb": usb_gate,
        "rst_sys_src_n": source, "rst_sys_n": [after(sys_rises, t, 2) for t in source],
        "rst_usb_n": [after(usb_rises, t, 2) for t in source],
        "fetch_en_o": fetch, "low_power_o": [] if blocked else [after(sys_rises, req[1], 2)],
        "observing": [START], "quiet": [], "vbus": [START + 1200, START + 1200 + 200 * high],
    }
    edges["dio_in_i"] = edges["vbus"]
    # For this reset history, USB J and six highs, the filter changes at U14 and U20.
    u = [t for t in usb_gate[::2] if t > START]
    s = [t for t in sys_gate[::2] if t > START]
    require(not set(u).intersection(s), "Coincident USB and system rises")
    samples = (13, 19) if high == 6 and not blocked else ()
    edges["power"] = [u[k] for k in samples]
    edges["link_q"] = [u[k + 1] for k in samples]
    edges["first_q"] = [after(s, t, 1) for t in edges["link_q"]]
    edges["second_q"] = [after(s, t, 1) for t in edges["first_q"] if t < s[-1]]
    return edges


def level(pin, bits):
    require(not set(bits) - {"0", "1"}, f"Unknown {pin} value {bits}")
    value = int(bits, 2)
    if pin in ("ack", "fetch_en_o"):
        require(value in (5, 10), f"Invalid {pin} {bits}")
        return int(value == 10)
    if pin == "dio_in_i":
        require(value in (0x1300, 0x3300), f"Unexpected USB pins {bits}")
        return value >> 13
    if pin == "rst_sys_src_n":
        require(value in (0, 1, 3), "Invalid reset sequence")
        return value >> 1  # Domain0Sel
    if pin == "pwrmgr_ast_req_o":
        require(value & 7 in (0, 7), "Partial clock request")
        return int(bool(value & 7))
    if pin == "roots":
        return int(value == 31)
    require(value in (0, 1), f"Unexpected {pin} value {bits}")
    return 1 - value if pin == "low_power_o" else value


def read(path, pins):
    """Record every toggle after reset assertion, including falling edges."""
    edges = {pin: [] for pin in pins}
    state = {}
    raw = {}
    for ps, delta in ast.wave.updates(path, set(pins)):
        t, remainder = divmod(ps, 1000)
        require(not remainder, f"Off-grid timestamp {ps}")
        if t == 0:
            raw = delta.copy()
            continue
        if not state:
            require(t == 5 and raw.get("rst_ni") == "1" and delta.get("rst_ni") == "0",
                    "Missing external reset assertion")
            raw.update(delta)
            require(raw.keys() == edges.keys(), "Incomplete initial state")
            state = {pin: level(pin, bits) for pin, bits in raw.items()}
            require(not any(state.values()), "Nonzero state after asynchronous reset")
            continue
        for key, bits in delta.items():
            value = level(key, bits)
            if value != state[key]:
                edges[key].append(t)
                state[key] = value
    require(state, "Missing reset history")
    return edges


def compare(expected, actual):
    for key, times in expected.items():
        if times != actual[key]:
            for n, (ref, seen) in enumerate(zip_longest(times, actual[key]), 1):
                require(ref == seen, f"{key} transition {n} expected {ref}, observed {seen}")


def summary(row, edges):
    def first(pin):
        return edges[pin][0] if edges[pin] else ""

    system = [t for t in edges["clk_sys"][::2] if t > START]
    usb = [t for t in edges["clk_usb"][::2] if t > START]
    values = {
        "first_sys": first("clk_sys"), "status": first("clk_status"), "source": first("rst_sys_src_n"),
        "usb_release": first("rst_usb_n"), "sys_release": first("rst_sys_n"), "passed_s": len(system),
        "previous": "", "change": "", "capture": "", "after_u": "", "ff2": "", "late": "", "changed": "",
    }
    if edges["rst_sys_n"]:
        previous, t = proof.interval(usb, system)
        require(previous > edges["rst_sys_n"][0], "Missing previous active sample")
        changes = [c for c in edges["link_q"] if previous < c < t]
        values.update(previous=previous - START, capture=t - START, after_u=bisect_left(usb, t),
                      change="|".join(str(c - START) for c in changes), late=int(bool(changes)),
                      changed=int(t in edges["first_q"]))
        if edges["second_q"]:
            values["ff2"] = edges["second_q"][0] - START
    return {**{key: row[key] for key in INPUTS}, **{k: str(v) for k, v in values.items()}}


def check(row, path):
    expected = reference(row)
    actual = read(path, expected)
    compare(expected, actual)
    # A separate reader checks AST validity and both FFs on every receiving edge.
    result, _, windows = ast.wave.measure(path)
    slow, fast = {"wait_otp": (5, 3), "wait_rom": (6, 7)}.get(row["name"], (6, 8))
    require(result["slow"] == slow and result["fast"] == fast and result["passed_u"] == 24,
            f"Unexpected final boot state in {path}")
    require(len(windows) == len(actual["first_q"]), f"Unexpected capture count in {path}")
    measured = summary(row, actual)
    require(measured == row, f"Expected {row}, observed {measured}")
    return measured, actual


def build(work, dut):
    replay = (clocks.HERE / "replay.sv").read_text().splitlines(keepends=True)
    top = (ast.AST / "ast.sv").read_text().splitlines(keepends=True)
    tb = ast.valid_harness(replay, top)
    pin = ".ast_clk_byp_ack_i(4'b0101)"
    require(tb.count(pin) == 1 and tb.count("module replay;") == 1, "Unexpected AST harness")
    tb = tb.replace(pin, ".ast_clk_byp_ack_i(ack)").replace("module replay;", """module replay;
  logic [3:0] ack = 4'b0101;
  integer at, width;
  initial begin
    if (!$value$plusargs("ack_at=%d", at) || !$value$plusargs("ack_width=%d", width))
      $fatal(1, "Missing ACK profile");
    if (width > 0) begin
      #(at) ack = 4'b1010;
      #(width) ack = 4'b0101;
    end
  end""")
    (work / "replay.sv").write_text(tb)
    rtl = [ast.AST / f"{name}.sv" for name in ast.SENSORS.split()]
    prim = [ast.GEN / f"{name}.sv" for name in ("prim_flop", "prim_flop_2sync", "prim_clock_buf")]
    subprocess.run(["iverilog", "-g2012", "-s", "replay", "-I", ast.HW / "ip/prim/rtl",
                    "-o", "sim.vvp", *rtl, *prim, dut, "replay.sv"], cwd=work, check=True, timeout=30)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--dut", type=Path, help="trusted dut.v from hold_usb_clocks")
    group.add_argument("--check", type=Path, help="recheck existing VCDs without tools or RTL")
    parser.add_argument("--link", type=Path, help="also prove captures using trusted hold_usb_review/dut.json")
    parser.add_argument("--output", type=Path, help="new simulation directory")
    args = parser.parse_args()
    rows = labels()
    if args.check:
        if args.output or args.link:
            parser.error("--check is read-only")
        out = args.check
    else:
        if not args.output:
            parser.error("--dut requires --output")
        ast.check_sources()
        clocks.check_sources(clocks.FILELIST.read_text())
        dut = args.dut.resolve(strict=True)
        out = args.output.resolve()
        out.mkdir(parents=True)
        (out / "dut.sha256").write_text(hashlib.sha256(dut.read_bytes()).hexdigest() + "  dut.v\n")
        with tempfile.TemporaryDirectory(dir=out) as tmp:
            work = Path(tmp)
            build(work, dut)
            for row in rows:
                ast.simulate(work, out, row["name"], [f"+{k}={row[k]}" for k in INPUTS[1:]])
    observed = [check(row, out / f"{row['name']}.vcd") for row in rows]
    if args.link:
        proof.run(args.link, out / "proof", observed)
    if args.output:
        ast.write_rows(out / "observed.csv", [row for row, _ in observed])
    print(f"PASS {len(rows)} USB clock and receiver profiles")


if __name__ == "__main__":
    main()
