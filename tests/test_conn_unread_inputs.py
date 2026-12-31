"""W240 whole-input review with an active clock, bit reader and hierarchy controls."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

BINARY = Path(sys.argv[1]).resolve()
RTL = (Path(__file__).parent / "conn/paired/unread_inputs.sv").read_text()


def check(rtl, expected, *, combined=False, enabled=True, extra=()):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "design.sv").write_text(rtl)
        Path(tmp, "clocks.sgdc").write_text(
            "current_design top\nclock -name top.clk -period 8 -edge {0 4} -domain SRC\n")
        cmd = [BINARY, "all" if combined else "conn", "--top", "top", "design.sv", "-o", "out", *extra]
        if combined:
            cmd.extend(["--cdc-sgdc", "clocks.sgdc", "--cdc-format", "json", "--conn-format", "json"])
        else:
            cmd.extend(["--format", "json"])
        if enabled:
            cmd.append("--conn-check-unread-inputs" if combined else "--check-unread-inputs")
        p = subprocess.run(cmd, cwd=tmp, capture_output=True, text=True, timeout=30)
        assert 0 <= p.returncode < 255, p.stderr
        doc = json.loads(Path(tmp, "out/conn" if combined else "out", "connect_report.json").read_text())
        hits = [i for i in doc["issues"] if i["type"] == "UNREAD_INPUT"]
        assert sorted(i["port"] for i in hits) == sorted(expected), hits
        assert all(i["severity"] == "WARN" for i in hits), hits
        assert {r["port"]: r["level"] for r in doc["analysis"]["risks"]
                if r["type"] == "UNREAD_INPUT"} == dict.fromkeys(expected, "LOW")
        if not combined:
            assert p.returncode == len(doc["issues"])
        return doc


TOP = ["top.debug", "top.rst_n"]
CHILD = ["top.u_rx.pad", "top.u_rx.spare"]
check(RTL, [], enabled=False, extra=("--check-unread",))
check(RTL, TOP + CHILD)
check(RTL, TOP + CHILD, combined=True)
check(RTL, TOP, extra=("--depth", "0"))
check(RTL.replace("word[0];", "word[0]^pad^spare[3];").replace("clk, payload", "clk, rst_n ? payload : debug"), [])
# References in uninstantiated branches cannot consume a port. A live
# hierarchical read must keep the specific instance's port out of the list.
for live in (0, 1):
    changed = RTL.replace("  rx u_rx", f"  if ({live}) begin : sel wire used = u_rx.pad ^ debug[0]; end\n  rx u_rx")
    check(changed, ["top.rst_n", "top.u_rx.spare"] if live else TOP + CHILD)
check(RTL.replace("output wire y);", "output wire y, output wire z);").replace(
    "  rx u_rx", "  rx second(clk, debug, enable, aux, z);\n  rx u_rx"),
    ["top.rst_n", *CHILD, "top.second.pad", "top.second.spare"])


# Unknown module directions do not prove the input has no consumer.
check("module top(input wire a,b); missing m(.d(a)); endmodule", ["top.b"],
      extra=("--ignore-unknown-modules",))
check("module top(input wire clk,a,unused); assert property (@(posedge clk) a); endmodule", ["top.unused"])
check("module top(input wire a,b,nc); wire x; alias x = a; endmodule", ["top.b"], extra=("--ignore-nc",))
check("module top(input wire d, input real b, input logic c[1:0], inout wire pad); endmodule", ["top.d"])

# Enabling input diagnostics must not change the existing output check.
both = RTL.replace("  rx u_rx", "  wire drop; rx other(clk,debug,enable,aux,drop); rx u_rx")
before = check(both, [], enabled=False, extra=("--check-unread",))
after = check(both, ["top.rst_n", *CHILD, "top.other.pad", "top.other.spare"], extra=("--check-unread",))
assert before["issues"] == [i for i in after["issues"] if i["type"] != "UNREAD_INPUT"]
assert [i["port"] for i in before["issues"]] == ["top.other.y"]

with tempfile.TemporaryDirectory() as tmp:
    waiver = Path(tmp, "waiver.yaml")
    waiver.write_text("waivers:\n  - type: UNREAD_INPUT\n    source: top.u_rx.pad\n    reason: reserved\n")
    waived = check(RTL, [*TOP, "top.u_rx.spare"], extra=("--waiver", waiver))
    assert [i["port"] for i in waived["waived_issues"]] == ["top.u_rx.pad"]

# A missing module has no port list to expand .* against. Only inputs
# visible at that site and not explicitly overridden may be consumed.
UNKNOWN = """module top(input wire a,b,c);
    if (1) begin : live
        wire c = 1'b0;
        missing m(.b(), .*);
    end
endmodule"""
check(UNKNOWN, ["top.b", "top.c"], extra=("--ignore-unknown-modules",))
check(UNKNOWN.replace("if (1)", "if (0)"), ["top.a", "top.b", "top.c"], extra=("--ignore-unknown-modules",))
check(UNKNOWN.replace("missing m", "sink m") + "\nmodule sink(input wire b,c); wire x=b^c; endmodule",
      ["top.a", "top.b", "top.c"])

# A bit-select on a write target still consumes its index. A partial
# net alias can serve an external reader without another data reference.
INDEXED = """module top(input logic clk, d, input wire [2:0] lane,
    input wire [7:0] data, output logic [7:0] q, output wire seen);
    wire [1:0] tap;
    alias tap = data[3:2];
    always_ff @(posedge clk) q[lane] <= d;
    assign seen = ^tap;
endmodule"""
check(INDEXED, [])
check(INDEXED.replace("q[lane]", "q[0]"), ["top.lane"])
check(INDEXED.replace("alias tap = data[3:2];", "assign tap = 2'b00;"), ["top.data"])

# Default disable expressions are stored on the scope rather than the assertion.
DISABLE = """module top(input wire clk, rst_n, valid, spare);
    default clocking cb @(posedge clk); endclocking
    default disable iff (!rst_n);
    assert property (valid);
endmodule"""
check(DISABLE, ["top.spare"])
check(DISABLE.replace("!rst_n", "1'b0"), ["top.rst_n", "top.spare"])
check(DISABLE.replace("default disable iff (!rst_n);", "").replace("(valid)", "(disable iff (!rst_n) valid)"),
      ["top.spare"])
SCOPED = DISABLE.replace("default disable", "if (1) begin : guard default disable").replace("endmodule", "end endmodule")
check(SCOPED, ["top.spare"])
check(SCOPED.replace("if (1)", "if (0)"), ["top.rst_n", "top.valid", "top.spare"])
