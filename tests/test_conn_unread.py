"""An output can drive a local net that nobody reads, even if its port is wired."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

BINARY = Path(sys.argv[1]).resolve()
LINKS = Path(__file__).parent / "conn/paired/links.sv"
RTL = """
module src(input logic [7:0] d, output wire [7:0] q);
    assign q = d;
endmodule
module sink(input logic [7:0] d, output wire b);
    assign b = ^d;
endmodule
module middle(input logic [7:0] d);
    wire [7:0] local_bus;
    src producer(d, local_bus);
endmodule
module top(input logic [7:0] d, input clk, output wire [7:0] direct,
           output logic sampled, output wire [5:0] used);
    wire [7:0] dropped, downstream, async_read, sliced, selected, aliased, alias_read;
    logic [7:0] discarded;
    src u_drop(d, dropped);
    src u_var(d, discarded);
    src u_out(d, direct);
    src u_open(d, );
    src u_sink(d, downstream);
    sink reader(downstream, used[0]);
    src u_ff(d, async_read);
    always_ff @(posedge clk) sampled <= async_read[3];
    src u_slice(d, sliced);
    assign used[1] = |sliced[6:2];
    src u_selected(d, selected);
    assign used[2] = selected[d[2:0]];
    src u_alias(d, aliased);
    alias alias_read = aliased;
    assign used[3] = |alias_read;
    middle read_outside(d);
    assign used[4] = ^read_outside.local_bus;
    middle no_tap(d);
    assign used[5] = d[0];
endmodule
"""


def run(rtl, *options, waiver=None):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "test.sv").write_text(rtl)
        command = [BINARY, "conn", "test.sv", "--top", "top", "-o", "out", "--format", "json", *options]
        if waiver:
            Path(tmp, "waiver.yaml").write_text(waiver)
            command += ["--waiver", "waiver.yaml"]
        p = subprocess.run(command, cwd=tmp, capture_output=True, text=True, timeout=30)
        assert 0 <= p.returncode < 255, p.stderr
        report = json.loads(Path(tmp, "out/connect_report.json").read_text())
        assert p.returncode == len(report["issues"]), report["summary"]
        return report


def check(rtl, expected):
    before = run(rtl)
    after = run(rtl, "--check-unread")
    unread = [i for i in after["issues"] if i["type"] == "UNREAD_OUTPUT"]
    assert [i for i in after["issues"] if i not in unread] == before["issues"]
    assert len(unread) == len(expected), unread
    assert {i["port"] for i in unread} == expected.keys(), unread
    for issue in unread:
        assert issue["severity"] == "WARN" and expected[issue["port"]] in issue["detail"], issue
    assert {r["port"]: r["level"] for r in after["analysis"]["risks"]
            if r["type"] == "UNREAD_OUTPUT"} == dict.fromkeys(expected, "LOW")


CASES = ("open_in", "omit_in", "floating_in", "unused_out", "const_tie")
check(LINKS.read_text(), {f"top.u_tx_{case}.flag": f"top.flag_{case}" for case in CASES})
check(RTL, {"top.u_drop.q": "top.dropped", "top.u_var.q": "top.discarded",
            "top.no_tap.producer.q": "top.no_tap.local_bus"})

# Reading one bit at the parent is enough to clear each whole-signal finding.
check(RTL.replace("d[0];", "dropped[0] ^ discarded[0] ^ no_tap.local_bus[0];"), {})

# Some response FIFOs use ready only in an assertion removed by synthesis.
ASSERT_ONLY = """
module producer(input wire a, output wire ready);
    assign ready = a;
endmodule
module top(input logic clk, a);
    wire ready;
    producer dut(a, ready);
    `ifndef SYNTHESIS
    assert property (@(posedge clk) a |-> ready);
    `endif
endmodule
"""
check(ASSERT_ONLY, {})
check("`define SYNTHESIS\n" + ASSERT_ONLY, {"top.dut.ready": "top.ready"})

shallow = run(RTL, "--check-unread", "--depth", "0", "--no-check-dangling")
assert {i["port"] for i in shallow["issues"]} == {"top.u_drop.q", "top.u_var.q"}
waived = run(RTL, "--check-unread", waiver="""waivers:
  - type: UNREAD_OUTPUT
    source: top.u_var.q
    reason: diagnostic sink
""")
assert [i["port"] for i in waived["waived_issues"]] == ["top.u_var.q"]
