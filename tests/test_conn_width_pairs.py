"""Check port conversions and data loss separately on neighboring RTL bindings."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

# Each binding specifies driver width, wire width, input expression, input
# port width, and the expression width when a port must implicitly resize it.
# Every pair has a clean control and a loss. The third variant drops only
# padding or implicitly extends data, so it must remain low risk under strict.
PAIRS = [
    ("slice", (12, 12, "n[7:0]", 8), (12, 12, "n", 8, 12)),
    ("bit", (12, 12, "n[1]", 1), (12, 12, "n", 1, 12)),
    ("cast", (12, 12, "12'(n)", 12), (12, 12, "8'(n)", 8)),
    ("cast_grow", (4, 4, "8'(n)", 8), (4, 4, "8'(2'(n))", 8)),
    ("cast_sliced", (12, 12, "8'(n[7:0])", 8), (12, 12, "8'(n)", 8)),
    ("explicit_pad", (4, 4, "{4'b0,n}", 8), (4, 4, "{4'b0,n}", 2, 8)),
    ("reversed", (8, 8, "{n[3:0],n[7:4]}", 8), (8, 8, "{n[3:0],n[7:4]}", 4, 8)),
    ("pad_slice", (4, 4, "n[3:0]", 4), (8, 4, "n[3:0]", 4), (4, 12, "n[3:0]", 4)),
    ("pad_cast", (4, 4, "4'(n)", 4), (8, 4, "4'(n)", 4), (4, 12, "4'(n)", 4)),
    ("pad_drop", (4, 4, "8'(n)", 8), (12, 8, "n", 8), (4, 12, "n", 8, 12)),
    ("narrow_drop", (12, 12, "n[7:0]", 8), (12, 4, "n", 8, 4)),
    ("pad_cast_wide", (4, 4, "8'(n)", 8), (12, 12, "12'(n)", 8, 12), (4, 4, "12'(n)", 8, 12)),
    ("pad_nested", (4, 4, "8'(12'(n))", 8), (4, 4, "8'(2'(n))", 8)),
    ("nested_loss", (8, 8, "8'(12'(n))", 8), (8, 8, "8'(4'(n))", 8)),
    ("implicit_bad", (12, 12, "n", 12), (12, 12, "n", 8, 12)),
    ("constant_pad", (8, 8, "{4'b0,n[3:0]}", 8), (8, 8, "{d[11:8],n}", 8, 12), (8, 8, "{4'b0,n}", 8, 12)),
    ("zero_expand", (8, 8, "8'(n)", 8), (8, 8, "12'(4'(n))", 8, 12), (8, 8, "12'(n)", 8, 12)),
    ("pad_bit", (8, 8, "8'(n[0])", 8), (8, 8, "8'(1'(n))", 8)),
    ("arith", (8, 8, "n+8'd1", 8), (8, 4, "n+8'd1", 8)),
    ("dyn", (8, 8, "n[d[2:0]]", 1), (8, 8, "n", 1, 8)),
    ("nested_select", (8, 8, "8'(n[3:0])", 8), (8, 8, "8'(4'(n))", 8)),
    ("pad_select", (8, 8, "8'(n[3:0])", 8), (8, 8, "4'(n)", 8, 4), (8, 8, "n[3:0]", 8, 4)),
    ("narrow_cast", (8, 8, "8'(n)", 8), (8, 8, "4'(n)", 8, 4)),
]


def design():
    rtl = ["""module src #(parameter W=8)(input logic [W-1:0] d, output wire [W-1:0] q);
                assign q=d; endmodule
              module snk #(parameter W=8)(input logic [W-1:0] i, output wire [W-1:0] q);
                assign q=i; endmodule
              module top(input logic clk, input logic [15:0] din, output wire [15:0] sampled);
                logic [15:0] d;
                always_ff @(posedge clk) d<=din;
                assign sampled=d;"""]
    expected = {}
    for name, *variants in PAIRS:
        cases: dict[str, tuple] = dict(zip(("ok", "loss", "pad"), variants))
        if name == "arith":
            # The unsized arithmetic probe checks only for spurious peer
            # mismatches. The sized pair tests a real loss before addition.
            cases["expr"] = (8, 8, "n+1", 8)
        for tag, binding in cases.items():
            source, wire, expr, sink, *actual = binding
            key = f"{name}_{tag}"
            rtl.append(f"wire [{wire-1}:0] n_{key}; wire [{sink-1}:0] out_{key};"
                       f"src #({source}) a_{key}(d[{source-1}:0],n_{key});"
                       f"snk #({sink}) b_{key}({expr.replace('n', 'n_'+key)},out_{key});")
            if tag not in ("loss", "pad"):
                continue
            ports = []
            if source != wire:
                ports.append((f"top.a_{key}.q", "output", source, wire))
            if actual:
                ports.append((f"top.b_{key}.i", "input", sink, actual[0]))
            expected[key] = ("HIGH" if tag == "loss" else "LOW", ports)
    return "\n".join(rtl + ["endmodule"]), expected


def check(binary, directory, expected, strict):
    out = directory / ("strict" if strict else "default")
    cmd = [binary, "conn", "pairs.sv", "--top", "top", "--format", "json", "--fail-on", "error", "-o", out]
    if strict:
        cmd.append("--strict-width")
    p = subprocess.run(cmd, check=False, cwd=directory, text=True, capture_output=True, timeout=30)
    expected_exit = sum(strict or level == "HIGH" for level, _ in expected.values())
    assert p.returncode == expected_exit, (strict, expected_exit, p.returncode, p.stderr)
    report = json.loads((out / "connect_report.json").read_text())
    # The combined command reads the clock contract in the CDC phase.
    # It must preserve every port conversion from the standalone command.
    cmd = [binary, "all", "pairs.sv", "--top", "top", "--cdc-sgdc", "clocks.sgdc",
           "--cdc-extended-checks", "--cdc-format", "json", "--conn-format", "json",
           "--metrics-format", "json", "-o", out / "all"]
    if strict:
        cmd.append("--conn-strict-width")
    p = subprocess.run(cmd, check=False, cwd=directory, text=True, capture_output=True, timeout=30)
    assert 0 <= p.returncode < 255, (p.returncode, p.stderr)
    cdc = json.loads((out / "all/cdc/cdc_report.json").read_text())
    assert [(d["name"], d["period_ns"]) for d in cdc["domains"]] == [("clk", 8)]
    assert cdc["summary"]["violations"] == cdc["summary"]["cautions"] == 0
    assert json.loads((out / "all/conn/connect_report.json").read_text()) == report
    # A clean control must still reach its peer. Arithmetic has no exact edge.
    edges = {(c["source"].split("[")[0], c["dest"].split("[")[0]) for c in report["connections"]}
    for name, *_ in PAIRS:
        if name != "arith":
            assert (f"top.a_{name}_ok.q", f"top.b_{name}_ok.i") in edges, name
    risks = report["analysis"]["risks"]
    assert len(risks) == len(report["issues"]) == len(expected)
    seen = set()
    for issue in report["issues"]:
        assert issue["type"] == "WIDTH_MISMATCH", issue
        key = issue["port"].split(".")[1][2:]
        assert key in expected and key not in seen, issue
        assert issue["port"] in (f"top.a_{key}.q", f"top.b_{key}.i"), issue
        seen.add(key)
        level, ports = expected[key]
        assert issue["severity"] == ("ERROR" if strict or level == "HIGH" else "WARN"), issue
        assert [risk["level"] for risk in risks if risk["port"] == issue["port"]] == [level], issue
        assert ("Truncation" in issue["detail"]) == (level == "HIGH"), issue
        if not ports:
            assert "lost" in issue["detail"] and "port_widths" not in issue, issue
        assert issue.get("port_widths", []) == [
            {"port": port, "direction": direction, "formal_width": formal, "actual_width": actual}
            for port, direction, formal, actual in ports
        ], issue
    assert seen == expected.keys(), expected.keys() - seen


def check_packed(binary, directory):
    bench = Path(__file__).resolve().parents[1] / "bench/conn_width"
    labels = json.loads((bench / "labels.json").read_text())
    out = directory / "packed"
    cmd = [binary, "conn", bench / "packed.sv", "--top", "packed_casts", "--format", "json", "-o", out]
    p = subprocess.run(cmd, check=False, cwd=directory, capture_output=True, text=True, timeout=30)
    expected_errors = sum(bool(row["lost"]) for row in labels.values())
    assert p.returncode == expected_errors, (p.returncode, expected_errors, p.stderr)
    report = json.loads((out / "connect_report.json").read_text())
    for name, label in labels.items():
        dest = "u_" + name
        driver = label["driver"]
        issues = [i for i in report["issues"] if i["dest"]["instance"] == "packed_casts." + dest]
        if label["lost"]:
            issue, = issues
            assert issue["type"] == "WIDTH_MISMATCH" and issue["severity"] == "ERROR", issue
            lo, hi = label["lost"]
            assert f"bits [{hi}:{lo}] lost" in issue["detail"], issue
        else:
            assert not issues, issues
        pairs = []
        for c in report["connections"]:
            if c["dest"] != f"packed_casts.{dest}.i[7:0]" or c["source"].startswith("packed_casts.bridge."):
                continue
            assert c["source"] == f"packed_casts.{driver}.q[7:0]" and c["kind"] == "direct", c
            # Replicas of a sign bit are separate one-bit edges. Only
            # the surviving low prefix identifies the narrowing site.
            if label["lost"] and c["source_bits"]["low"] == 0:
                net = label.get("net", "a" if driver == "tx" else "b")
                assert c["narrowing"] == {"net": "packed_casts." + net, "width": label["lost"][0],
                                          "cast": label.get("cast", True)}, c
            else:
                assert "narrowing" not in c, c
            src, dst = c["source_bits"], c["dest_bits"]
            pairs.extend(zip(range(src["low"], src["high"] + 1), range(dst["low"], dst["high"] + 1), strict=True))
        expected = [(int(bit), i) for i, bit in enumerate(reversed(label["lanes_msb_first"])) if bit != "-"]
        assert sorted(pairs) == sorted(expected), (name, pairs, expected)

    # A conditional, an overwritten assignment and an inverted operand
    # cannot establish the same single-assignment copy.
    (directory / "guards.sv").write_text("""
module guards(input wire [7:0] d, input wire sel, output wire [7:0] mixed, replaced, inverted);
    wire [7:0] a;
    producer tx(d, a);
    logic [3:0] branch, temp;
    logic [7:0] changed;
    always_comb if (sel) branch = a; else branch = a[7:4];
    always_comb begin temp = a; temp = a[7:4]; end
    always_comb changed = {4'b0, ~a[3:0]};
    consumer u_mixed({4'b0, branch}, mixed);
    consumer u_replaced({4'b0, temp}, replaced);
    consumer u_inverted(changed, inverted);
endmodule
""")
    out = directory / "guards"
    cmd = [binary, "conn", "guards.sv", bench / "packed.sv", "--top", "guards", "--format", "json", "-o", out]
    subprocess.run(cmd, check=True, cwd=directory, capture_output=True, text=True, timeout=30)
    report = json.loads((out / "connect_report.json").read_text())
    assert not report["issues"], report["issues"]
    assert {c["dest"] for c in report["connections"]} == {
        f"guards.u_{name}.i[7:0]" for name in ("mixed", "replaced", "inverted")
    }
    assert all(c["kind"] == "approximate" and "narrowing" not in c for c in report["connections"])


def check_shared_wire(binary, directory):
    # A second producer already starts at six bits. It did not pass
    # through the first producer's eight-to-six-bit conversion.
    (directory / "shared.sv").write_text("""
module tx #(parameter W=8)(input wire [W-1:0] d, output wire [W-1:0] q);
    assign q=d;
endmodule
module top(input wire [7:0] d, input wire [5:0] narrow, output wire [7:0] q);
    wire [7:0] a;
    tx wide(d, a);
    wire [5:0] m = a;
    tx #(6) shared(narrow, m);
    wire [3:0] t = m;
    tx sink({2'b0, m[5:4], t}, q);
endmodule
""")
    out = directory / "shared"
    cmd = [binary, "conn", "shared.sv", "--top", "top", "--format", "json", "-o", out]
    result = subprocess.run(cmd, check=False, cwd=directory, capture_output=True, text=True, timeout=30)
    assert 0 <= result.returncode < 255, result.stderr
    report = json.loads((out / "connect_report.json").read_text())
    issue, = [row for row in report["issues"] if row["type"] == "WIDTH_MISMATCH"]
    assert issue["source"]["instance"] == "top.wide" and "bits [7:6] lost" in issue["detail"], issue


if __name__ == "__main__":
    rtl, expected = design()
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / "pairs.sv").write_text(rtl)
        (directory / "clocks.sgdc").write_text("current_design top\nclock -name top.clk -period 8 -edge {0 4} -domain SRC\n")
        for strict in (False, True):
            check(Path(sys.argv[1]).resolve(), directory, expected, strict)
        check_packed(Path(sys.argv[1]).resolve(), directory)
        check_shared_wire(Path(sys.argv[1]).resolve(), directory)
