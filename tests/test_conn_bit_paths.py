"""Compare reported bits with the RTL's source positions, independent of row merging."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

BINARY = Path(sys.argv[1]).resolve()
PRELUDE = """typedef struct packed {logic [3:0] hi, lo;} pair_t;
module src #(parameter W=1)(output wire [W-1:0] d); assign d='1; endmodule
module sink(input wire [7:0] d); endmodule
"""


def run(design, *options):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "test.sv").write_text(PRELUDE + design)
        p = subprocess.run([BINARY, "conn", "test.sv", "--top", "probe", "--format", "json",
                            "-o", "out", "-q", *options], cwd=tmp, capture_output=True, text=True)
        assert p.returncode != 255, p.stderr
        report = json.loads(Path(tmp, "out/connect_report.json").read_text())
        assert p.returncode == min(254, len(report["issues"])), p.stderr
        return report


def gaps(report):
    result = {}
    for issue in report["issues"]:
        assert issue["type"] == "UNDRIVEN_INPUT" and issue["severity"] == "ERROR", issue
        assert issue["port"] not in result, issue
        result[issue["port"]] = {
            bit for r in issue["undriven_bits"] for bit in range(r["low"], r["high"] + 1)
        }
    return result


def masks(mode):
    # Batch all 256 drive masks in one elaboration. Each bit has its own
    # source instance, so swapping two lanes cannot pass by counting edges.
    modules = []
    expected = set()
    missing = {}
    order = 4 if mode == "swap" else 0
    for mask in range(256):
        name = f"m{mask}"
        body = ["wire [7:0] a;", "logic clk; pair_t s;" if mode == "ff_output" else "wire pair_t s;"]
        writes = []
        for bit in range(8):
            if mode == "child_output":
                body.append(f"src u{bit}(a[{bit}]);")
            if not mask & (1 << bit):
                continue
            field = f"s.{'hi' if bit >= 4 else 'lo'}[{bit % 4}]"
            if mode != "child_output":
                target = field if mode == "port_bits" else f"a[{bit}]"
                body.append(f"src u{bit}({target});")
            if mode == "ff_output":
                writes.append(f"always_ff @(posedge clk) {field}<=a[{bit}];")
            elif mode not in ("port_bits", "wire"):
                writes.append(f"assign {field}=a[{bit}];")
            if mode not in ("ff_input", "ff_output"):
                expected.add((f"probe.{name}.u{bit}.d", f"probe.{name}.k.d[7:0]", bit ^ order))
        if mode == "child_output":
            modules.append(f"module child{mask}(input wire [7:0] a, output wire pair_t s); "
                           + " ".join(writes) + " endmodule")
            body.append(f"child{mask} child(a,s);")
        elif mode == "wire":
            body.append("assign s=a;")
        else:
            body.extend(writes)
        if mode == "ff_input":
            body.append("logic clk; logic [7:0] y; always_ff @(posedge clk) y<=s;")
        elif mode == "swap":
            body.append("wire [7:0] y; assign y={s.lo,s.hi};")
        else:
            body.append("wire [7:0] y=s;" if mode == "wire_init" else "wire [7:0] y; assign y=s;")
        body.append("sink k(y);")
        modules.append(f"module {name}; " + " ".join(body) + " endmodule")
        if mask != 255:
            endpoint = "y" if mode == "ff_input" else "k.d"
            missing[f"probe.{name}.{endpoint}"] = {i ^ order for i in range(8) if not mask & (1 << i)}
    modules.append("module probe; " + " ".join(f"m{i} m{i}();" for i in range(256)) + " endmodule")
    report = run("\n".join(modules))
    actual = set()
    for c in report["connections"]:
        if ".u" in c["source"] and ".k." in c["dest"]:
            assert c["kind"] == "direct" and c["source_bits"] == {"low": 0, "high": 0}, c
            assert c["dest_bits"]["low"] == c["dest_bits"]["high"], c
            actual.add((c["source"], c["dest"], c["dest_bits"]["low"]))
    assert actual == expected, (mode, len(actual), len(expected))
    observed = gaps(report)
    assert observed == missing, (mode, len(observed), len(missing), list(observed.items())[:2])


def path(body, lanes, missing, kind="direct", endpoint="k.d"):
    report = run("module probe; wire [7:0] a,y; pair_t s; " + body + " endmodule")
    actual = set()
    for c in report["connections"]:
        if c["dest"].startswith("probe.k."):
            assert c["kind"] == kind, c
            src, dest = c["source_bits"], c["dest_bits"]
            assert src["high"] - src["low"] == dest["high"] - dest["low"], c
            for i in range(src["high"] - src["low"] + 1):
                actual.add((c["source"].split(".")[1], src["low"] + i, dest["low"] + i))
    assert actual == lanes, (body, actual, lanes)
    assert gaps(report) == ({"probe." + endpoint: set(missing)} if missing else {}), (body, report["issues"])
    assert not report["summary"]["bit_flow_gap_count"], body


def port_cases():
    low = {("u", i, i) for i in range(4)}
    swap = {("u", i, i + 4) for i in range(4)}
    path("src #(8) u({s.hi,s.lo}); assign y=s; sink k(y);",
         {("u", i, i) for i in range(8)}, [])
    path("src #(4) u(a[3:0]); src #(4) h(a[7:4]); assign s=a; sink k({s.lo,s.hi});",
         swap | {("h", i, i) for i in range(4)}, [])
    path("src #(4) u(a[3:0]); assign s=a; sink k({s.lo,s.hi});", swap, range(4))
    path("src #(4) u(a[3:0]); assign s='{lo:a[3:0],hi:a[7:4]}; assign y=s; sink k(y);",
         low, range(4, 8))
    path("src #(4) u(a[3:0]); assign s=a; logic clk; logic [7:0] q;"
         "always_ff @(posedge clk) q<={s.lo,s.hi}; sink k(q);", set(), range(4), endpoint="q")


def array_cases():
    for decl in ("pair_t [1:0] arr;", "pair_t arr[0:1];"):
        start = decl + "src #(4) u(a[3:0]); src #(4) h(a[7:4]); assign arr[0].hi=a[7:4]; "
        path(start + "assign arr[1].lo=a[3:0]; assign y=arr[1]; sink k(y);",
             {("u", i, i) for i in range(4)}, range(4, 8))
        path(start + "assign arr[1].hi[2:1]=a[1:0]; assign y=arr[1]; sink k(y);",
             {("u", 0, 5), ("u", 1, 6)}, [0, 1, 2, 3, 4, 7])


def comb_cases():
    start = "src #(4) u(a[3:0]); "
    end = " assign y=s; sink k(y);"
    low = {("u", i, i) for i in range(4)}
    path(start + "always_comb begin s.lo=a[3:0]; s.hi=a[7:4]; end" + end,
         low, range(4, 8), "approximate")
    path(start + "always_comb begin s='0; s.lo=a[3:0]; end" + end,
         low, [], "approximate")
    path(start + "always_comb for (int j=0; j<4; j++) s.lo[j]=a[j];" + end, low, range(4, 8))
    path(start + "always_comb for (int j=3; j>=0; j--) begin s.hi[3-j]=a[j]; end" + end,
         {("u", i, 7-i) for i in range(4)}, range(4))
    path(start + "always_comb for (int j=0; j<4; j++) s.lo[0]=a[j];" + end,
         {("u", 3, 0)}, range(1, 8))
    path(start + "assign s=a; assign y=s ^ 8'h5a; sink k(y);", low, range(4, 8), "approximate")


def register_cases():
    start = "src #(4) u(s.lo); logic clk; logic [7:0] q; "
    path(start + "always @(posedge clk) q<=s; sink k(q);", set(), range(4, 8), endpoint="q")
    path(start + "always_ff @(posedge clk) begin q[7:4]<=s.lo; q[3:0]<=s.hi; end sink k(q);",
         set(), range(4), endpoint="q")
    path(start + "always_ff @(posedge clk) if (1'b0) q<=s; else q<='0; sink k(q);", set(), [])
    path(start + "logic [7:0] init=s; sink k(init);", set(), [])


if __name__ == "__main__":
    register_cases()
    comb_cases()
    array_cases()
    port_cases()
    for mode in ("wire", "fields", "swap", "port_bits", "wire_init", "child_output", "ff_input", "ff_output"):
        masks(mode)
