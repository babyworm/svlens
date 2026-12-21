"""Only an exact, sole copy can carry a known undriven wire bit to an input."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def run(rtl):
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "test.sv").write_text(rtl)
        cmd = [Path(sys.argv[1]).resolve(), "conn", "test.sv", "--top", "top", "--format", "json", "-o", "out"]
        result = subprocess.run(cmd, cwd=directory, capture_output=True, text=True, timeout=30)
        assert 0 <= result.returncode < 255, result.stderr
        return json.loads(Path(directory, "out/connect_report.json").read_text())["issues"]


def origin(name, low, high):
    return [{"signal": "top." + name, "bits": [{"low": low, "high": high}]}]


def probe(body):
    return run(f"""
        module sink(input wire [3:0] data, output wire [3:0] q);
          assign q = data;
        endmodule
        module top(input wire [7:0] d, output wire [3:0] q);
          wire [7:0] a;
          wire [3:0] b;
          {body}
          sink u(b, q);
        endmodule
    """)


if __name__ == "__main__":
    issues = run((Path(__file__).parent / "conn/paired/links.sv").read_text())
    for name in ("alias_hole", "partial"):
        issue, = [i for i in issues if i["port"] == "top.u_rx_" + name + ".data"]
        assert issue.get("undriven_origins") == origin("a_" + name, 6, 7), issue

    sliced = "assign a[5:0] = d[5:0]; wire [3:0] relay = a[7:4]; assign b = relay;"
    issue, = probe(sliced)
    assert issue["port"] == "top.u.data" and issue["type"] == "UNDRIVEN_INPUT", issue
    assert issue["undriven_bits"] == [{"low": 2, "high": 3}], issue
    assert issue["undriven_origins"] == origin("a", 6, 7), issue
    issue, = probe("assign b = {a[0],a[6],a[1],a[7]}; assign a[5:0] = d[5:0];")
    assert issue["undriven_bits"] == [{"low": 0, "high": 0}, {"low": 2, "high": 2}], issue
    assert issue["undriven_origins"] == origin("a", 6, 7), issue
    for body in (sliced + "assign a[7:6] = d[7:6];",
                 sliced + "assign b[3:2] = d[1:0];",
                 "assign b = a[3:0]; assign a[3:0] = b;"):
        assert not [i for i in probe(body) if i["type"] == "UNDRIVEN_INPUT"], body
    # These expressions preserve a known gap but do not prove an exact copy.
    for body in ("assign b = a[d[1:0] +: 4];", "assign b = a[3:0] ^ 4'h3;"):
        issue, = probe(body)
        assert issue["type"] == "UNDRIVEN_INPUT" and "undriven_origins" not in issue, issue
