"""Compare svlens with four-state Icarus simulation of every four-bit mask."""
import json
import subprocess
import sys
import tempfile
from itertools import product
from pathlib import Path


def expressions():
    for op, mask in product(("&", "|", "^", "~^"), range(16)):
        yield f"a {op} 4'h{mask:x}"
        yield f"4'h{mask:x} {op} a"
    for op, count in product(("<<", ">>"), range(6)):
        yield f"a {op} {count}"


def write_case(root, exprs, driven, ascending, alias):
    bounds = "[4:7]" if ascending else "[7:4]"
    lines = ["module sink(input wire [3:0] i, output wire [3:0] q); assign q = i; endmodule",
             f"module top(input wire [3:0] d, output wire [3:0] q [0:{len(exprs)-1}]);",
             f"wire {bounds} a;"]
    for bit in range(4):
        if driven & (1 << bit):
            lines.append(f"assign a[{7-bit if ascending else 4+bit}] = d[{bit}];")
    for i, expr in enumerate(exprs):
        if alias:
            lines.append(f"wire [3:0] relay{i} = {expr};")
            expr = f"relay{i}"
        lines.append(f"sink u{i}({expr}, q[{i}]);")
    (root / "matrix.sv").write_text("\n".join([*lines, "endmodule", ""]))
    (root / "tb.sv").write_text(f"""
module tb;
    top dut(.d(4'hf));
    initial begin
        #1;
        for (int i = 0; i < {len(exprs)}; i++) $display("%b", dut.q[i]);
    end
endmodule
""")


def compare(root, binary):
    subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", "matrix.sv", "tb.sv"],
                   cwd=root, check=True, timeout=30)
    rows = subprocess.check_output(["vvp", "sim"], cwd=root, text=True, timeout=30).splitlines()
    expected = [[i for i, v in enumerate(row[::-1]) if v in "xz"] for row in rows]
    cmd = [binary, "conn", "matrix.sv", "--top", "top", "--format", "json", "-o", "out"]
    result = subprocess.run(cmd, cwd=root, check=False, capture_output=True, text=True, timeout=30)
    assert 0 <= result.returncode < 255, result.stderr
    issues = json.loads((root / "out/connect_report.json").read_text())["issues"]
    actual = {}
    for issue in issues:
        assert issue["type"] == "UNDRIVEN_INPUT" and issue["severity"] == "ERROR", issue
        actual[issue["port"]] = [i for r in issue["undriven_bits"] for i in range(r["low"], r["high"]+1)]
    assert result.returncode == len(actual) == len(issues)
    return expected, actual


def sweep(binary):
    exprs = list(expressions())
    total = positives = missed = false_alarms = wrong_bits = 0
    with tempfile.TemporaryDirectory() as tmp:
        for case in product(range(16), (False, True), (False, True)):
            write_case(Path(tmp), exprs, *case)
            expected, actual = compare(Path(tmp), binary)
            for i, (expr, gaps) in enumerate(zip(exprs, expected, strict=True)):
                reported = actual.get(f"top.u{i}.i", [])
                total += 1
                positives += bool(gaps)
                if gaps == reported:
                    continue
                if not (missed or false_alarms or wrong_bits):
                    print(f"First mismatch in {case}, {expr}, expected {gaps}, got {reported}")
                missed += not reported
                false_alarms += not gaps
                wrong_bits += bool(gaps and reported)
    print(f"{total} cases, {positives} positives, {missed} missed, {false_alarms} false alarms, "
          f"{wrong_bits} wrong bit sets")
    assert not (missed or false_alarms or wrong_bits)


if __name__ == "__main__":
    sweep(Path(sys.argv[1]).resolve())
