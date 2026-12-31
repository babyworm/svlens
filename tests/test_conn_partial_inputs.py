"""Check direct W287a port gaps separately from alias reads and fully open ports."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

BINARY = Path(sys.argv[1]).resolve()
RTL = (Path(__file__).parent / "conn/paired/input_gaps.sv").read_text()


def check(rtl, expected, *, combined=False, enabled=True):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "design.sv").write_text(rtl)
        Path(tmp, "clocks.sgdc").write_text(
            "current_design top\nclock -name top.clk -period 8 -edge {0 4} -domain SRC\n")
        cmd = [BINARY, "all" if combined else "conn", "--top", "top", "design.sv", "-o", "out"]
        if combined:
            cmd.extend(["--cdc-sgdc", "clocks.sgdc", "--cdc-format", "json", "--conn-format", "json"])
        else:
            cmd.extend(["--format", "json", "--fail-on", "error"])
        if enabled:
            cmd.append("--conn-warn-partial-inputs" if combined else "--warn-partial-inputs")
        p = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, timeout=30)
        assert 0 <= p.returncode < 255, p.stderr
        doc = json.loads(Path(tmp, "out/conn" if combined else "out", "connect_report.json").read_text())
        hits = [i for i in doc["issues"] if i["type"] == "UNDRIVEN_INPUT"]
        assert {i["port"]: i["severity"] for i in hits} == expected, hits
        assert len(hits) == len(expected)
        if not combined:
            assert p.returncode == sum(i["severity"] == "ERROR" for i in doc["issues"])
        return doc


# a, b and h have a gap on the actual wire itself. c and l are entirely
# undriven. e, f and g read holes upstream through local assignments.
direct = {"top." + name + ".d" for name in "abh"}
all_errors = {"top." + name + ".d": "ERROR" for name in "abcefghl"}
review = {port: "WARN" if port in direct else "ERROR" for port in all_errors}
before = check(RTL, all_errors, enabled=False)
after = check(RTL, review)
check(RTL, review, combined=True)
assert before["analysis"]["risks"] == after["analysis"]["risks"]
assert [dict(i, severity="ERROR") for i in after["issues"]] == before["issues"]

# A second missing slice can make a port entirely undriven. An upstream
# read and a direct gap in the same concatenation must also remain errors.
for expr in ("{missing,missing}", "{missing,replay[7:4]}"):
    check(RTL.replace("{missing,d[3:0]}", expr), {**review, "top.b.d": "ERROR"})
check(RTL.replace("direct_hole[5:0]=d[5:0]", "direct_hole=d"),
      {k: v for k, v in review.items() if k != "top.a.d"})

with tempfile.TemporaryDirectory() as tmp:
    p = subprocess.run([BINARY, "conn", "--warn-partial-inputs", "--no-check-undriven",
                        "--top", "top", "-o", tmp, Path(__file__).parent / "conn/paired/input_gaps.sv"],
                       text=True, capture_output=True, timeout=30)
    assert p.returncode == 255 and "conflicts" in p.stderr, p.stderr


def gap_case(declarations, expr, grade):
    rtl = f"""module sink(input wire [7:0] d, output wire y);
 assign y = ^d;
endmodule
module top(input wire [7:0] d, output wire y);
 {declarations}
 sink u({expr}, y);
endmodule
"""
    check(rtl, {"top.u.d": grade})


# An untracked operand must never qualify its partner for the lower grade.
for high in (4095, 4096):
    for actual in ("{m,jumbo[3:0]}", "{jumbo[3:0],m}"):
        gap_case(f"wire [3:0] m; wire [{high}:0] jumbo;", actual, "ERROR")
gap_case("wire [3:0] m;", "{m,d[3:0]}", "WARN")

# Constant padding must preserve the adjacent hole in both operand orders.
for pad, grade in (("{4{1'b0}}", "WARN"), ("{4{1'bz}}", "ERROR"), ("{4{1'bx}}", "ERROR"),
                   ("{4{'0}}", "WARN"), ("{4{'z}}", "ERROR"), ("{2{{2{1'b0}}}}", "WARN"),
                   ("NIL", "WARN"), ("FLOATING", "ERROR"), ("{N{1'b1}}", "WARN")):
    decl = "localparam int N=4; localparam logic [3:0] NIL='0, FLOATING='z;"
    for expr, low in (("{missing," + pad + "}", 4), ("{" + pad + ",missing}", 0)):
        rtl = RTL.replace("wire [3:0] missing;", "wire [3:0] missing; " + decl).replace("{missing,d[3:0]}", expr)
        for enabled, expected in ((False, all_errors), (True, {**review, "top.b.d": grade})):
            doc = check(rtl, expected, enabled=enabled)
            hit, = [i for i in doc["issues"] if i["port"] == "top.b.d" and i["type"] == "UNDRIVEN_INPUT"]
            assert hit["undriven_bits"] == [{"low": low, "high": low + 3}], hit
gap_case("wire [3:0] m;", "{m,{0{1'b1}},4'bz}", "ERROR")
gap_case("wire [3:0] m;", "{m,{4{m[0]}}}", "ERROR")
gap_case("wire [3:0] m;", "{m,{4{d[0]}}}", "WARN")

# Known padding contributes a real lane. An X/Z literal, a forwarded Z
# or an unrelated driven slice cannot justify reducing a port's grade.
pads = (Path(__file__).parent / "conn/paired/input_pads.sv").read_text()
pad_grades = {f"top.{pin}.d": ("WARN" if pin in "abh" else "ERROR") for pin in "abcefghj"}
check(pads, pad_grades)
check(pads, pad_grades, combined=True)
gap_case("wire [3:0] m;", "{m,{2'b0,2'b11}}", "WARN")
gap_case("wire [4096:0] jumbo; wire [7:0] a; assign a[3:0] = jumbo[3:0];", "a", "ERROR")
gap_case("wire [3:0] m; wire [3:0] a; assign a = d[7] ? d[3:0] : 4'bz;", "{m,a}", "ERROR")

# Syntactic assignments alone do not guarantee a driven register.
def register_case(body, grade):
    gap_case("wire [3:0] m; logic [3:0] x; always_ff @(posedge d[7]) begin " + body + " end",
             "{m,x}", grade)


for branch in ("if (1'b0) x<=d[3:0]; else x<='z;", "x<=d[3:0]; x<='z;",
               "if (1'b0) x<=d[3:0];", "if (d[6]) x<=d[3:0]; else x<='x;"):
    register_case(branch, "ERROR")
register_case("if (!d[5]) x<='0; else x<=d[3:0];", "WARN")
register_case("x<=d[3:0];", "WARN")

# Valid operands alone do not make the expression a known drive.
for value in ("4'd1 / 4'd0", "d[3:0] % 4'd0", "4'd1 / 4'bx", "d[31:28]", "{4{d[10]}}", "d[d[5:2] +: 4]"):
    gap_case(f"wire [3:0] m, x; assign x={value};", "{m,x}", "ERROR")
for value in ("d[3:0]", "{4{d[0]}}", "d[3:0] / 4'd2", "d[7:4] & d[3:0]"):
    gap_case(f"wire [3:0] m, x; assign x={value};", "{m,x}", "WARN")

# A replication can be the entire actual. All copies contribute to
# the input offsets, but one floating source is still one origin.
repeat = (Path(__file__).parent / "conn/paired/input_repeat.sv").read_text()
grades = {f"top.{name}.d": "ERROR" if name in "ae" else "WARN" for name in "abef"}
check(repeat, {k: "ERROR" for k in grades}, enabled=False)
for combined in (False, True):
    doc = check(repeat, grades, combined=combined)
    by_port = {i["port"]: i for i in doc["issues"] if i["type"] == "UNDRIVEN_INPUT"}
    for name, intervals in {"a": [(0, 7)], "b": [(2, 3), (6, 7)], "e": [(0, 7)], "f": [(0, 1), (4, 5)]}.items():
        issue = by_port[f"top.{name}.d"]
        assert issue["undriven_bits"] == [{"low": lo, "high": hi} for lo, hi in intervals], issue
        assert len(issue["undriven_origins"]) == 1
        assert len(issue["undriven_origins"][0]["bits"]) == 1
check(repeat.replace("none, lo;", "none = d, lo;").replace("lo[1:0] = d[1:0]", "lo = d"), {})
