"""Repair one port binding at a time. Every unrelated issue must stay unchanged."""
from collections import Counter
import json
from pathlib import Path
import subprocess
import sys
import tempfile

FIXTURES = Path(__file__).parent / "conn" / "paired"


def width(severity, *bindings):
    return ("WIDTH_MISMATCH", severity, "HIGH" if severity == "ERROR" else "LOW",
            tuple(("top." + port, direction, formal, actual) for port, direction, formal, actual in bindings))


def undriven(port, low=0, high=0):
    return ("UNDRIVEN_INPUT", "ERROR", "MEDIUM", ("top." + port, low, high))


def dangling(port):
    return ("DANGLING_OUTPUT", "WARN", "LOW", ("top." + port,))


# Each change preserves instance names and formal port widths. A resize
# on both sides of a shared wire is one finding with two distinct ports.
LINKS = [
    (undriven("u_rx_open_in.valid"), (".valid()", ".valid(flag_open_in)")),
    (dangling("u_tx_open_out.flag"), (".flag()", ".flag(flag_open_out)")),
    (undriven("u_rx_omit_in.valid"), (".y(q_omit_in)", ".valid(flag_omit_in),.y(q_omit_in)")),
    (dangling("u_tx_omit_out.flag"), (".data(link_omit_out));", ".data(link_omit_out),.flag(flag_omit_out));")),
    (undriven("u_rx_floating_in.valid"), ("wire float_wire;", "wire float_wire = en;")),
    (width("ERROR", ("u_tx_narrow.data", "output", 8, 4), ("u_rx_narrow.data", "input", 8, 4)),
     ("[3:0] link_narrow", "[7:0] link_narrow")),
    (width("WARN", ("u_tx_wide.data", "output", 8, 12), ("u_rx_wide.data", "input", 8, 12)),
     ("[11:0] link_wide", "[7:0] link_wide")),
    (width("ERROR", ("u_rx_rx_shrink.data", "input", 4, 8)),
     (".data(link_rx_shrink), .valid", ".data(link_rx_shrink[3:0]), .valid")),
    (width("WARN", ("u_rx_rx_grow.data", "input", 12, 8)),
     (".data(link_rx_grow), .valid", ".data({4'b0,link_rx_grow}), .valid")),
    (width("ERROR", ("u_tx_tx_shrink.data", "output", 12, 8)), ("[7:0] link_tx_shrink", "[11:0] link_tx_shrink"),
     (".data(link_tx_shrink), .valid", ".data(link_tx_shrink[7:0]), .valid")),
    (width("WARN", ("u_tx_tx_grow.data", "output", 4, 8)), ("[7:0] link_tx_grow", "[3:0] link_tx_grow"),
     (".data(link_tx_grow), .valid", ".data({4'b0,link_tx_grow}), .valid")),
    (width("WARN", ("u_tx_parent_in.value", "input", 8, 4)), ("d[3:0]),.data(link_parent_in", "d),.data(link_parent_in")),
    (width("ERROR", ("u_rx_parent_out.y", "output", 8, 4)), ("[3:0] q_parent_out", "[7:0] q_parent_out")),
    (undriven("u_rx_partial.data", 6, 7), ("a_partial[5:0] = link_partial[5:0]", "a_partial = link_partial")),
    (undriven("u_rx_alias_hole.data", 6, 7), ("a_alias_hole[5:0] = link_alias_hole[5:0]", "a_alias_hole = link_alias_hole")),
    (width("WARN", ("u_rx_slice_pad.data", "input", 8, 4)), ("link_slice_pad[3:0]", "link_slice_pad[7:0]")),
    (width("WARN", ("u_tx_wire_in.value", "input", 8, 4)), ("[3:0] small_in = d[3:0]", "[7:0] small_in = d")),
    (width("ERROR", ("u_rx_wire_out.y", "output", 8, 4)), ("[3:0] small_out", "[7:0] small_out"),
     ("{small_out, small_out}", "small_out")),
]

BOUNDARY = [
    (width("INFO", ("u_signed.word", "input", 8, 4)), (", sd, gate", ", 8'(sd), gate")),
    (width("ERROR", ("u_truncate.word", "input", 8, 12)), (", d, gate", ", d[7:0], gate")),
    (width("WARN", ("u_concat_short.word", "input", 8, 4)), ("{d[9:8],launch[3:2]}", "{d[11:8],launch[3:0]}")),
    (width("WARN", ("u_small_cast.word", "input", 8, 4)), ("4'(d)", "8'(d)")),
    (undriven("u_bus_hole.word", 4, 7), ("wire [3:0] unbound;", "wire [3:0] unbound = d[11:8];")),
    (undriven("u_open_pos_input.valid"), ("launch, , q7", "launch, gate, q7")),
    (dangling("u_open_pos_output.parity"), ("[8:0] parity", "[9:0] parity"), ("q8, );", "q8, parity[9]);")),
    (width("ERROR", ("u_out_bit.y", "output", 8, 1)), ("output wire flag", "output wire [7:0] flag")),
]


def observed(issue, risk):
    kind = issue["type"]
    if kind == "WIDTH_MISMATCH":
        evidence = tuple((w["port"], w["direction"], w["formal_width"], w["actual_width"])
                         for w in issue["port_widths"])
    elif kind == "UNDRIVEN_INPUT":
        interval, = issue["undriven_bits"]
        evidence = (issue["port"], interval["low"], interval["high"])
    else:
        assert kind == "DANGLING_OUTPUT", issue
        evidence = (issue["port"],)
    return kind, issue["severity"], risk, evidence


def check(binary, design, cases, controls):
    rtl = (FIXTURES / f"{design}.sv").read_text()
    for name in controls:
        assert name + "(" in rtl, name
    with tempfile.TemporaryDirectory() as directory:
        for fixed in range(-1, len(cases)):
            text = rtl
            if fixed >= 0:
                for old, new in cases[fixed][1:]:
                    assert text.count(old) == 1, old
                    text = text.replace(old, new)
            Path(directory, "test.sv").write_text(text)
            for strict in (False, True):
                out = Path(directory, f"case-{fixed}-{strict}")
                cmd = [binary, "conn", "test.sv", "--top", "top", "--format", "json", "--fail-on", "error", "-o", out]
                if strict:
                    cmd.append("--strict-width")
                p = subprocess.run(cmd, cwd=directory, capture_output=True, text=True, timeout=30)
                assert 0 <= p.returncode < 255, p.stderr
                doc = json.loads((out / "connect_report.json").read_text())
                expected = Counter()
                for i, ((kind, severity, risk, evidence), *_) in enumerate(cases):
                    if i != fixed:
                        level = "ERROR" if strict and kind == "WIDTH_MISMATCH" else severity
                        expected[kind, level, risk, evidence] += 1
                risks = {r["port"]: r["level"] for r in doc["analysis"]["risks"]}
                assert len(risks) == len(doc["analysis"]["risks"]) == len(doc["issues"])
                actual = Counter(observed(issue, risks[issue["port"]]) for issue in doc["issues"])
                assert actual == expected, (design, fixed, strict, expected - actual, actual - expected)
                assert p.returncode == sum(k[1] == "ERROR" for k in expected), (design, fixed, strict)


if __name__ == "__main__":
    svlens = Path(sys.argv[1]).resolve()
    check(svlens, "links", LINKS, ("u_rx_clean", "u_rx_unused_out", "u_rx_alias_good", "u_rx_const_tie",
                                   "u_tx_select_ok", "u_rx_concat_ok"))
    check(svlens, "boundary", BOUNDARY, ("u_sized_cast", "u_concat_good"))
