"""Report proven wire holes once, at the receiving input or the local wire."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def run(rtl, *options, combined=False, save=None, added=None):
    with tempfile.TemporaryDirectory() as directory:
        Path(directory, "test.sv").write_text(rtl)
        mode = "all" if combined else "conn"
        cmd = [Path(sys.argv[1]).resolve(), mode, "test.sv", "--top", "top", "-o", "out", *options]
        cmd.extend(["--conn-format" if combined else "--format", "json"])
        result = subprocess.run(cmd, check=False, cwd=directory, capture_output=True, text=True, timeout=30)
        assert 0 <= result.returncode < 255, result.stderr
        path = Path(directory, "out/conn" if combined else "out", "connect_report.json")
        assert path.exists(), result.stderr
        doc = json.loads(path.read_text())
        if save:
            save.write_text(path.read_text())
        if added is not None:
            assert doc["diff"]["counts"]["issues_added"] == added, doc["diff"]
            assert result.returncode == added, result.stderr
        elif not combined:
            assert result.returncode == len(doc["issues"]), result.stderr
        for risk in doc["analysis"]["risks"]:
            if risk["type"] == "UNDRIVEN_NET":
                assert risk["level"] == "MEDIUM", risk
        return doc["issues"]


def origin(name, low, high):
    return [{"signal": "top." + name, "bits": [{"low": low, "high": high}]}]


def probe(body, *options):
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
    """, *options)


def masked_inputs():
    bench = Path(__file__).resolve().parents[1] / "bench/conn_undriven"
    labels = json.loads((bench / "labels.json").read_text())
    binary = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        for options in ([], ["--warn-partial-inputs"], ["--check-undriven-nets"], ["-GRepair=1"],
                        ["--no-check-undriven"]):
            cmd = [binary, "conn", bench / "masked.sv", "--top", "masked_inputs", "--format", "json",
                   "-o", "out", *options]
            p = subprocess.run(cmd, check=False, cwd=tmp, capture_output=True, text=True, timeout=30)
            assert 0 <= p.returncode < 255, p.stderr
            doc = json.loads(Path(tmp, "out/connect_report.json").read_text())
            gaps = {}
            for issue in doc["issues"]:
                assert (issue["type"], issue["severity"]) == ("UNDRIVEN_INPUT", "ERROR"), issue
                assert "undriven_origins" not in issue, issue
                gaps[issue["port"]] = [bit for r in issue["undriven_bits"] for bit in range(r["low"], r["high"] + 1)]
            expected = {f"masked_inputs.u_{name}.i": case["gaps"] for name, case in labels.items() if case["gaps"]}
            if "-GRepair=1" in options or "--no-check-undriven" in options:
                expected = {}
            assert gaps == expected and p.returncode == len(expected), (options, gaps, expected)

            # The value can change through a mask or a shift. Even an
            # unmasked lane is not a declaration of signal identity.
            pairs = []
            for c in doc["connections"]:
                assert c["kind"] == "approximate" and c["source"] == "masked_inputs.tx.q[3:0]", c
                src, dst = c["source_bits"], c["dest_bits"]
                pairs.extend((c["dest"], a, b) for a, b in zip(range(src["low"], src["high"] + 1),
                                                               range(dst["low"], dst["high"] + 1), strict=True))
            lanes = [(f"masked_inputs.u_{name}.i[7:0]", int(bit), i) for name, case in labels.items()
                     for i, bit in enumerate(reversed(case["tx_msb_first"])) if bit != "-"]
            assert sorted(pairs) == sorted(lanes), (options, pairs, lanes)


if __name__ == "__main__":
    masked_inputs()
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

    local = (Path(__file__).parent / "conn/paired/local_reads.sv").read_text()
    assert run(local) == []
    flag = "--check-undriven-nets"
    for combined in (False, True):
        hits = run(local, "--conn-check-undriven-nets" if combined else flag, combined=combined)
        expected = {"top.partial": (4, 7), "top.source": (3, 7), "top.plain": (0, 0), "top.untouched": (0, 7)}
        assert len(hits) == len(expected) and {i["port"] for i in hits} == expected.keys(), hits
        for i in hits:
            assert (i["type"], i["severity"]) == ("UNDRIVEN_NET", "ERROR"), i
            lo, hi = expected[i["port"]]
            assert i["undriven_bits"] == [{"low": lo, "high": hi}], i

    fixed = local.replace("endmodule", '''
        assign partial[7:4] = d[7:4];
        assign source[7:3] = d[7:3];
        assign plain = d[0];
        assign untouched = d;
    endmodule''')
    assert run(fixed, flag) == []
    assert probe(sliced, flag) == probe(sliced)
    assert probe("assign b = a[3:0]; assign a[3:0] = b;", flag) == []
    assert run((Path(__file__).parent / "conn/paired/links.sv").read_text(), flag) == issues

    asc = '''module top(input wire [2:0] d, output wire u, v);
        wire [2:9] w;
        assign w[6] = d[0];
        assign u = ^w[4 +: 3];
        assign v = w[9];
        endmodule'''
    item, = run(asc, flag, "--no-check-undriven")
    assert item["port"] == "top.w" and item["undriven_bits"] == [
        {"low": 0, "high": 0}, {"low": 4, "high": 5}], item
    for other in ("wire [2:9] x = '0; alias x = w;", "assign w = 'z;", "pullup p(w[4]);"):
        assert run(asc.replace("endmodule", other + " endmodule"), flag) == [], other
    assert run(asc.replace("w[4 +: 3]", "w[d]").replace("w[9]", "w[6]"), flag) == []

    wide = "module top(output wire b); wire [4095:0] w; assign b = ^w; endmodule"
    item, = run(wide, flag)
    assert item["undriven_bits"] == [{"low": 0, "high": 4095}], item
    assert run(wide.replace("4095", "4096"), flag) == []

    # A direct port binding or D input already owns the diagnostic.
    captured = '''module top(input logic clk, output logic q, output wire t);
        wire a; wire relay = a; assign t = relay;
        always_ff @(posedge clk) q <= relay;
        endmodule'''
    bound = '''module child(input wire x, output wire u); assign u = x; endmodule
        module top(output wire t, u); wire a; child c(a,u); assign t = a; endmodule'''
    for rtl, sink in ((captured, "top.q"), (bound, "top.c.x")):
        hit, = run(rtl, flag)
        assert (hit["type"], hit["port"]) == ("UNDRIVEN_INPUT", sink), hit
        assert run(rtl, flag, "--no-check-undriven") == []

    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp, "base.json")
        run(asc, flag, save=base)
        opts = (flag, "--diff", base, "--fail-on", "none", "--fail-on-diff")
        run(asc.replace("w[6] =", "w[8] ="), *opts, added=1)
        run(asc.replace("w[9]", "w[6]"), *opts, added=0)
        waiver = Path(tmp, "waiver.yaml")
        waiver.write_text("waivers:\n  - type: UNDRIVEN_NET\n    source: top.w\n    reason: unused probe\n")
        assert run(asc, flag, "--waiver", waiver) == []

    # A child on one slice cannot account for a local read of the other.
    split = (Path(__file__).parent / "conn/paired/split_reads.sv").read_text()
    expected = {"top.a": [{"low": 4, "high": 7}], "top.second.d": [{"low": 0, "high": 3}]}
    for result in (run(split, flag), run(split, "--conn-check-undriven-nets", combined=True)):
        assert len(result) == 2 and {r["port"]: r["undriven_bits"] for r in result} == expected, result
    # The second sink owns the low hole. Only the disjoint local lanes
    # remain to be reported when both halves float.
    both = split.replace("assign b[7:4] = d;", "").replace("t[4] = ^b[3:0]", "t[4] = ^b")
    assert {r["port"]: r["undriven_bits"] for r in run(both, flag)} == {
        **expected, "top.b": [{"low": 4, "high": 7}]}
    assert [r["port"] for r in run(split.replace("a[7:4]", "a[3:0]"), flag)] == ["top.second.d"]

    # A child can write a single bit or read a fixed slice through an
    # expression without supplying any of the other observed bits.
    side = """module sink(input wire [3:0] p, output wire y); assign y = ^p; endmodule
        module top(input wire [7:0] d, output wire y, obs);
        wire [8:0] x;
        assign x[3:0] = d[3:0];
        assign obs = ^x[8:4];
        sink u(x[3:0], y);
        endmodule"""
    for operand, writer, low in (("x[3:0]", "sink k(d[3:0], x[4]);", 5),
                                 ("unsigned'(x[3:0])", "", 4), ("x[3:0] ^ 4'b0", "", 4)):
        rtl = side.replace("sink u(x[3:0]", f"{writer} sink u({operand}")
        assert run(rtl) == []
        for result in (run(rtl, flag), run(rtl, "--conn-check-undriven-nets", combined=True)):
            assert [(i["type"], i["port"], i["undriven_bits"]) for i in result] == [
                ("UNDRIVEN_NET", "top.x", [{"low": low, "high": 8}])], result
        assert run(rtl.replace("assign obs", f"assign x[8:{low}] = d[{8-low}:0]; assign obs"), flag) == []

    for opaque in ("wire tap; alias tap = x[4];", "pullup p(x[4]);", "bus b(x[4]);"):
        rtl = "module bus(inout wire p); endmodule\n" + side.replace("assign obs", opaque + " assign obs")
        assert not any(i["type"] == "UNDRIVEN_NET" for i in run(rtl, flag)), opaque

    # Competing writers on one lane must neither hide other holes nor
    # turn the overlapping lane into a hole.
    conflict = side.replace("sink u(", "sink k(d[3:0], x[4]); assign x[4] = d[0]; sink u(")
    items = run(conflict, flag)
    assert sorted(i["type"] for i in items) == ["MULTIPLE_DRIVERS", "UNDRIVEN_NET"], items
    assert next(i["undriven_bits"] for i in items if i["type"] == "UNDRIVEN_NET") == [{"low": 5, "high": 8}]
    assert next(i["driver_overlap"] for i in items if i["type"] == "MULTIPLE_DRIVERS") == [{"low": 4, "high": 4}]
    assert [i["type"] for i in run(conflict.replace("x[4] = d[0]", "x[8:4] = d[4:0]"), flag)] == ["MULTIPLE_DRIVERS"]
