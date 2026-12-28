"""Optional stress test for the walk's expansion budget. Generate the RTL locally."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def check(binary, aliases):
    with tempfile.TemporaryDirectory() as tmp:
        with Path(tmp, "top.sv").open("w") as rtl:
            print("module top(input logic a, b, d, output logic q);", file=rtl)
            print("logic s; always_ff @(posedge a) s <= d;", file=rtl)
            source = "s"
            for i in range(aliases):
                print(f"wire l{i} = {source};", file=rtl)
                source = f"l{i}"
            print(f"always_ff @(posedge b) q <= {source}; endmodule", file=rtl)
        cmd = [binary, "cdc", "--top", "top", "top.sv", "--extended-checks", "--format", "json", "-q", "-o", "."]
        result = subprocess.run(cmd, cwd=tmp, check=False, capture_output=True, timeout=120)
        assert result.returncode == 1, result.stderr
        rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
    violations = [r for r in rows if r["category"] == "VIOLATION"]
    assert [(r["source"], r["dest"], r["rule"]) for r in violations] == [("top.s", "top.q", "Ac_cdc01")]
    setup = [r for r in rows if r["rule"] == "Setup_trace"]
    if aliases < 100000:
        assert not setup, setup
    else:
        row, = setup
        assert row["path"] == ["top.q"]
        assert row["trace_issues"] == [{"kind": "traversal_limit", "limit": 100000}]


if __name__ == "__main__":
    for depth in (99999, 100000):
        check(Path(sys.argv[1]).resolve(), depth)
    print("Verified a raw clock crossing at the expansion budget and one signal beyond it.")
