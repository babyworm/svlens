"""Compare reported bits with the RTL's source positions, independent of row merging."""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

BINARY = Path(sys.argv[1]).resolve()
PRELUDE = """typedef struct packed {logic [3:0] hi, lo;} pair_t;
module src #(parameter W=1)(output wire [W-1:0] d); assign d='1; endmodule
module sink(input wire [7:0] d); endmodule
module tiny(input wire d); endmodule
module relay(input wire [1:0] a, output wire [1:0] b); assign b=a; endmodule
"""


def run(design, *options):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "test.sv").write_text(PRELUDE + design)
        p = subprocess.run([BINARY, "conn", "test.sv", "--top", "probe", "--format", "json",
                            "-o", "out", "-q", *options], cwd=tmp, capture_output=True, text=True, check=False)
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


def trace_paths(body, mapping, *, inputs="[3:0]", extra="", actual="a", conservative=False, computed=False):
    # A scalar port on each end makes both directions observable, including
    # any false paths through the intermediate module's whole-port summary.
    n = len(mapping)
    design = f"""
{extra}
module bridge(input wire {inputs} i, output logic [{n-1}:0] o);
  {body}
endmodule
module probe;
  wire [3:0] a;
  wire [{n-1}:0] b;
  src u0(a[0]), u1(a[1]), u2(a[2]), u3(a[3]);
  bridge p({actual},b);
  tiny {', '.join(f'r{k}(b[{k}])' for k in range(n))};
endmodule
"""
    expected = {(int(u), r) for r, lanes in enumerate(mapping) for u in lanes if u != "."}
    forward, reverse = set(), set()
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "test.sv").write_text(PRELUDE + design)
        for fanout, count in ((True, 4), (False, n)):
            for k in range(count):
                port = f"probe.u{k}.d" if fanout else f"probe.r{k}.d"
                p = subprocess.run([BINARY, "conn", "test.sv", "--top", "probe", "--trace", port,
                                    "--format", "json", "-o", "out"], cwd=tmp, capture_output=True, text=True, check=False)
                assert 0 <= p.returncode < 255, p.stderr
                if fanout:
                    forward.update((k, int(v)) for v in re.findall(r"-> probe\.r(\d+)\.d ", p.stdout))
                else:
                    reverse.update((int(u), k) for u in re.findall(r"<- probe\.u(\d+)\.d ", p.stdout))
        if computed:
            rows = json.loads(Path(tmp, "out/connect_report.json").read_text())["connections"]
            found = set()
            for row in rows:
                source = re.fullmatch(r"probe\.u(\d+)\.d", row["source"])
                dest = re.fullmatch(r"probe\.r(\d+)\.d", row["dest"])
                if source and dest:
                    assert row["kind"] == "approximate", row
                    found.add((int(source[1]), int(dest[1])))
            assert found == expected, (body, found, expected)
    assert expected <= forward and expected <= reverse, (body, forward, reverse, expected)
    if not conservative:
        assert forward == reverse == expected, (body, forward, reverse, expected)


def bypassed_assignment():
    for guard, select, exits in (("i[0]", "0", True), ("i[2]", "2", True),
                                 ("1'b0", "", True), ("i[0]", "", False)):
        block = (f"if ({guard}) disable blk; o=~i;" if exits else
                 f"o=~i; if ({guard}) disable blk;")
        doc = run(f"""
module bridge(input wire [3:0] i,output logic [3:0] o);
  always_comb begin : blk {block} end
endmodule
module probe;
  wire [3:0] a,b;
  src u0(a[0]), u1(a[1]), u2(a[2]), u3(a[3]);
  bridge p(a,b);
  tiny r0(b[0]), r1(b[1]), r2(b[2]), r3(b[3]);
endmodule""")
        pairs = set()
        for row in doc["connections"]:
            if row["source"].startswith("probe.u") and row["dest"].startswith("probe.r"):
                u = row["source"].removeprefix("probe.u").removesuffix(".d")
                r = row["dest"].removeprefix("probe.r").removesuffix(".d")
                pairs.add((u, r))
                if u != r:
                    assert row["kind"] == "approximate" and "source_bits" not in row, row
        expected = {(u, r) for u in "0123" for r in "0123" if u == r or u == select}
        assert pairs == expected, (block, pairs, expected)


def trace_cases():
    for expr, lanes in (("{i[0],i[1],i[2],i[3]}", "3210"), ("{2{i[1:0]}}", "0101"),
                        ("{2'b0,~i[2:1]}", "12.."), ("i ^ 4'b0101", "0123"),
                        ("i & 4'b0101", "0.2."), ("i | 4'b0101", ".1.3"),
                        ("i << 1", ".012"), ("i >> 1", "123."), ("2'(i)", "01"),
                        ("$signed(i)", "012333"), ("~i", "0123..")):
        trace_paths(f"assign o={expr};", lanes)
    trace_paths("assign o={i[5:4],i[7:6]};", "2301", inputs="[7:4]")
    trace_paths("assign o={i[2:3],i[0:1]};", "2301", inputs="[0:3]")
    trace_paths("always_comb begin o[1:0]=i[3:2]; o[3:2]=i[1:0]; end", "2301")
    trace_paths("always_comb o=~i;", "0123")
    trace_paths("always_comb o=i^(i>>1);", ("01", "12", "23", "3"), computed=True)
    trace_paths("always_comb o=(i+4'd1)&4'b0101;", ("0", ".", "012", "."), computed=True)
    trace_paths("always_comb o=i;", "01")

    # Truncation drops high addend bits. A sign cast cannot turn a
    # computed source into a direct copy, even at the same width.
    for op in ("+", "-"):
        trace_paths(f"assign o=i[2:0]{op}i[3];", ("03", "013"), computed=True)
        trace_paths(f"assign o=i[3]{op}i[2:0];", ("03",), computed=True)
        trace_paths(f"assign o=$signed(i[1:0]){op}$unsigned(i[3:2]);", ("02", "0123"), computed=True)
        trace_paths(f"assign o=$signed(i[1:0]){op}$signed(i[3:2]);", ("02",), computed=True)

    trace_paths("assign o='{0:i[3],1:i[2],2:i[1],3:i[0]};", "3210")
    trace_paths("assign o='{default:i[3],1:i[2]};", "3233")
    trace_paths("wire [0:3] t; assign t='{0:i[3],1:i[2],2:i[1],3:i[0]}; assign o=~t;", "0123")
    trace_paths("typedef struct packed {logic [1:0] hi,lo;} pair; pair v;"
                " assign v='{hi:'{0:i[0],1:i[1]},lo:'{0:i[2],1:i[3]}}; assign o=~v;", "2301")
    # A FIFO mask controls readiness independently of its payload.
    word = "typedef struct packed {logic [1:0] data, mask;} word_t;"
    trace_paths("assign o=~&i.mask;", ("01",), inputs="word_t", extra=word, computed=True)
    trace_paths("assign o={^i.data,~&i.mask};", ("01", "23"), inputs="word_t", extra=word, computed=True)
    trace_paths("always_comb begin o=1'b0; if (~&i.mask) o=i.data[0]; end",
                ("012",), inputs="word_t", extra=word, computed=True)
    # An unknown choice must not silently discard either field.
    for unknown in ("1'bx", "1'bz"):
        trace_paths(f"assign o={unknown} ? ^i.data : ^i.mask;", ("0123",), inputs="word_t", extra=word, computed=True)
    trace_paths("assign o='{i[0],i[1],i[2],i[3]};", "3210")
    trace_paths("assign o=i;", "3..3", actual="a[3]?4'b0101:4'b1100")
    trace_paths("assign o=i;", ("0", "123"), inputs="[1:0]", actual="{a[3]?a[2]:a[1],a[0]}")
    inner = "module inner(input wire [3:0] a, output wire [3:0] z); assign z={a[2],a[0],a[3],a[1]}; endmodule"
    trace_paths("inner u(i,o);", "1302", extra=inner)
    trace_paths("wire [3:0] x; inner u(i,x); inner v(x,o);", "3210", extra=inner)
    half = "module half(input wire [1:0] a, output wire [1:0] z); assign z=a; endmodule"
    trace_paths("half u(i[3:2],o[1:0]); half v(i[1:0],o[3:2]);", "2301", extra=half)
    trace_paths("inner u(i[3]?i:~i,o);", ("13","3","03","23"), extra=inner, conservative=True)

    for rhs in ("i", "~i"):
        trace_paths(f"always_comb begin : blk if (i[0]) disable blk; o={rhs}; end",
                    ("0", "01", "02", "03"), conservative=True)

    # Missing expressions, hidden writes and cycles must never yield a
    # partial whitelist. Each real path must survive in both directions.
    trace_paths("assign o={i[3],i[2:1]+{1'b0,i[0]},i[0]};", ("0", "01", "012", "3"))
    trace_paths("assign o={i[3:1],i[i[1:0]]};", ("0123","1","2","3"), conservative=True)
    trace_paths("always_comb begin o=~i; if(i[3]) o[1]=i[2]; end",
                ("0","123","2","3"), conservative=True)
    trace_paths("wire [3:0] t; assign t=i; assign t={i[0],i[3:1]}; assign o=~t;",
                ("01","12","23","30"), conservative=True)
    trace_paths("wire [3:0] t; assign t={t[3],i[2:0]}; assign o=~t;", "012.", conservative=True)


def truncated_input_cases():
    # Separate drivers expose a missing or swapped bit even if the bus
    # itself is present. Only the two rightmost lanes reach the relay.
    for ascending in (False, True):
        order = [3, 2, 1, 0] if ascending else [0, 1, 2, 3]
        for actual in ("x", "2'(x)", "x[2:3]" if ascending else "x[1:0]"):
            decl = "[0:3]" if ascending else "[3:0]"
            drivers = " ".join(f"src u{j}(x[{bit}]);" for j, bit in enumerate(order))
            design = (f"module probe; wire {decl} x; wire [1:0] m; {drivers} "
                      f"relay p({actual},m); tiny r0(m[0]),r1(m[1]); endmodule")
            report = run(design, "--trace", "probe.u0.d")
            paths = set()
            for row in report["connections"]:
                if not row["source"].startswith("probe.u"):
                    continue
                assert row["kind"] == "direct" and row["source_bits"] == {"low": 0, "high": 0}, row
                dest = row["dest_bits"]
                assert dest["high"] == dest["low"], row
                paths.add((row["source"], row["dest"], dest["low"]))
            expected = {(f"probe.u{j}.d", "probe.p.a[1:0]", j) for j in range(2)}
            expected |= {(f"probe.u{j}.d", f"probe.r{j}.d", 0) for j in range(2)}
            assert paths == expected, (actual, decl, paths)
            issues = [(i["type"], i["port"], i["severity"]) for i in report["issues"]]
            assert issues == ([("WIDTH_MISMATCH", "probe.p.a", "ERROR")] if actual == "x" else []), issues


def relay_lanes(expr, lanes, kind="direct", signed=""):
    # Each symbol names a different driver. A dash denotes a constant lane.
    report = run(f"""
module bit_source(output wire {signed} d); assign d='1; endmodule
module bridge(input wire {signed} [3:0] i, output wire [7:0] o); assign o={expr}; endmodule
module probe;
    wire [3:0] a;
    wire [7:0] y;
    bit_source u0(a[0]),u1(a[1]),u2(a[2]),u3(a[3]);
    bridge p(a,y);
    sink k(y);
endmodule""")
    paths = []
    for row in report["connections"]:
        if row["source"].startswith("probe.u") and row["dest"] == "probe.k.d[7:0]":
            assert row["kind"] == kind and row["source_bits"] == {"low": 0, "high": 0}, row
            assert row["dest_bits"]["high"] == row["dest_bits"]["low"], row
            paths.append((row["source"], row["dest_bits"]["low"]))
    expected = [(f"probe.u{src}.d", j) for j, src in enumerate(lanes) if src != "-"]
    assert sorted(paths) == sorted(expected), (expr, paths, expected)
    assert not report["issues"] and not report["summary"]["bit_flow_gap_count"], expr


def input_lanes(expr, lanes, signed="", implicit_width=0):
    # Compare the actual binding and the connection through the relay.
    width = len(lanes)
    output = "y" if width == 8 else "{4'b0,y}"
    report = run(f"""
module stage(input wire [{width-1}:0] i, output wire [{width-1}:0] o); assign o=i; endmodule
module probe;
    wire {signed} [0:3] x;
    wire [{width-1}:0] y;
    src u0(x[3]),u1(x[2]),u2(x[1]),u3(x[0]);
    stage p({expr},y);
    sink k({output});
endmodule""")
    rows = []
    for c in report["connections"]:
        if not c["source"].startswith("probe.u"):
            continue
        if not lanes.strip("-"):
            # A coarse dependency is allowed for an unsupported expression.
            assert c["kind"] == "approximate" and "source_bits" not in c and "dest_bits" not in c, c
            continue
        assert c["source_bits"] == {"low": 0, "high": 0}, c
        assert c["dest_bits"]["low"] == c["dest_bits"]["high"], c
        rows.append((c["source"], c["dest"], c["dest_bits"]["low"], c["kind"]))
    expected = []
    for j, source in enumerate(lanes):
        if source != "-":
            driver = f"probe.u{source}.d"
            expected.append((driver, f"probe.p.i[{width-1}:0]", j, "direct" if implicit_width else "approximate"))
            expected.append((driver, "probe.k.d[7:0]", j, "approximate"))
    assert sorted(rows) == sorted(expected), (expr, rows, expected)
    if implicit_width:
        issue, = report["issues"]
        assert issue["type"] == "WIDTH_MISMATCH", issue
        assert issue["severity"] == ("INFO" if signed else "WARN"), issue
        assert issue["port_widths"] == [
            {"port": "probe.p.i", "direction": "input", "formal_width": width, "actual_width": implicit_width}
        ], issue
    else:
        assert not report["issues"], report["issues"]


def extension_inputs():
    input_lanes("x", "0123----", implicit_width=4)
    input_lanes("x", "01233333", signed="signed", implicit_width=4)
    input_lanes("x[1:2]", "12------", implicit_width=2)


def transformed_inputs():
    input_lanes("~x", "0123")
    input_lanes("~x", "0123----")
    input_lanes("~x[1:2]", "12------")
    input_lanes("$signed(x)", "01233333")
    input_lanes("$signed(x[1:2])", "12222222")
    input_lanes("$unsigned(x)", "0123----", signed="signed")
    # A logical reduction and a non-positional operand cannot be projected.
    input_lanes("!x", "--------")
    input_lanes("~(x+1'b1)", "--------")


def widened_cases():
    # Only the sign bit fans out. Complementing zero padding does not
    # turn it into a data dependency.
    relay_lanes("$signed(i)", "01233333", "approximate")
    relay_lanes("$signed(i[2:1])", "12222222", "approximate")
    relay_lanes("$unsigned(i)", "0123----", "approximate", signed="signed")
    relay_lanes("~i", "01233333", "approximate", signed="signed")
    relay_lanes("~i", "0123----", "approximate")
    relay_lanes("~i[2:1]", "12------", "approximate")


def replication_cases():
    relay_lanes("{{4{i[3]}},i}", "01233333")
    relay_lanes("{4{i[2:1]}}", "12121212")
    relay_lanes("{2{1'b0,i[2:0]}}", "012-012-")
    relay_lanes("{4'b0,i}", "0123----")


def inverted_cases():
    # Bitwise complement preserves positions, never signal identity.
    path("src #(4) u(a[3:0]); assign y=~a; sink k(y);",
         {("u", bit, bit) for bit in range(4)}, range(4, 8), "approximate")
    relay_lanes("{4'b0,~i}", "0123----", "approximate")
    relay_lanes("{3'b0,~i[2:1],3'b0}", "---12---", "approximate")
    logical = run("module probe; wire [7:0] a; src #(8) u(a); wire y=!a; tiny k(y); endmodule")
    assert not any(c["kind"] == "direct" or "source_bits" in c for c in logical["connections"])


def binary_lanes(expr, lanes):
    # Keep each source and sink independent even with ascending declarations.
    for order in ("[3:0]", "[2:5]"):
        report = run(f"""
module route(input wire {order} i, output wire {order} o);
    localparam logic [3:0] MASK = 4'b0110;
    assign o={expr};
endmodule
module probe;
    wire [3:0] a,y;
    src u0(a[0]),u1(a[1]),u2(a[2]),u3(a[3]);
    route p(a,y);
    tiny r0(y[0]),r1(y[1]),r2(y[2]),r3(y[3]);
endmodule""")
        pairs = []
        for row in report["connections"]:
            if row["source"].startswith("probe.u") and row["dest"].startswith("probe.r"):
                assert row["kind"] == "approximate", row
                pairs.append((row["source"], row["dest"]))
        expected = [(f"probe.u{s}.d", f"probe.r{d}.d") for d, group in enumerate(lanes) for s in group if s != "-"]
        assert sorted(pairs) == sorted(expected), (expr, order, pairs, expected)
        assert not report["issues"], report["issues"]


def mask_cases():
    for mask in range(16):
        for op, pass_bit in (("&", 1), ("|", 0)):
            expected = "".join(str(i) if ((mask >> i) & 1) == pass_bit else "-" for i in range(4))
            binary_lanes(f"i {op} 4'b{mask:04b}", expected)
            binary_lanes(f"4'b{mask:04b} {op} i", expected)
    binary_lanes("i & MASK", "-12-")
    binary_lanes("i + 4'b0101", ("0", "01", "012", "0123"))
    for expr in ("i & 4'bx101", "i | 4'b01z1", "i & ~i"):
        binary_lanes(expr, "----")


def computed_cast_cases():
    # A size cast can discard a lane or replicate its sign bit.
    trace_paths("assign o=4'(i >> 1);", "123.", computed=True)
    trace_paths("assign o=2'(i ^ (i >> 2));", ("02", "13", ".", "."), computed=True)
    trace_paths("assign o=2'($signed(i) >>> 1);", "1222", computed=True)
    trace_paths("assign o=6'($signed(i[2:0])) >>> 1;", "1222", computed=True)
    trace_paths("assign o=7'($unsigned(i[0:2] ^ i[1:3]));", ("01", "12", "23", "."),
                inputs="[0:3]", computed=True)


def power_of_two_division_cases():
    for expr, lanes in (("i / 4'd2", "123."), ("i % 4", "01.."),
                        ("i[3:1] % 3'd4", "12.."), ("i[2:0] / 3'd2", "12.."),
                        ("5'(i ^ (i >> 2)) / 5'd2", ("13", "2", "3", "."))):
        trace_paths(f"assign o={expr};", lanes, computed=True)
    # A possible zero divisor must leave the fallback paths available.
    trace_paths("assign o=i / i[0];", ("0123",) * 4, conservative=True)


def division_cases():
    def signed(x):
        return x if x < 8 else x - 16

    for expr, value in (("i / 4'd3", lambda i: i // 3),
                        ("i % 4'd3", lambda i: i % 3),
                        ("$signed(i) / 4'sd2", lambda i: int(signed(i) / 2)),
                        ("$signed(i) % 4'sd4", lambda i: signed(i) - 4 * int(signed(i) / 4)),
                        ("i / {2'b0,i[1],1'b1}", lambda i: i // ((i & 2) | 1)),
                        ("i % {2'b0,i[1],1'b1}", lambda i: i % ((i & 2) | 1)),
                        ("i / (i[0] ? 4'd2 : 4'd1)", lambda i: i // (1 + (i & 1))),
                        ("i % {2'b0,~i[0],i[0]}", lambda i: i % (2 - (i & 1))),
                        ("i / (i == 0 ? 4'd1 : i)", lambda i: int(i != 0))):
        lanes = [[bit for bit in range(4)
                  if any((value(x) ^ value(x ^ (1 << bit))) & (1 << out) for x in range(16))]
                 for out in range(4)]
        trace_paths(f"assign o={expr};", lanes, computed=True)
    for op in ("/", "%"):
        trace_paths(f"assign o=i {op} (i == 1 ? 4'd1 : i);", ("0123",) * 4, conservative=True)


def shift_cases():
    for amount in range(6):
        left = "".join(str(bit - amount) if bit >= amount else "-" for bit in range(4))
        right = "".join(str(bit + amount) if bit + amount < 4 else "-" for bit in range(4))
        binary_lanes(f"i << {amount}", left)
        binary_lanes(f"i >> {amount}", right)
    # Check all 16 input assignments, including a shift amount that
    # shares its bits with the data being shifted.
    for expr, shift in (("i << i", lambda i: i << i), ("1 << i", lambda i: 1 << i)):
        lanes = [[bit for bit in range(4)
                  if any((shift(x) ^ shift(x ^ (1 << bit))) & (1 << out) for x in range(16))]
                 for out in range(4)]
        binary_lanes(expr, lanes)
    for expr in ("i >> 2'bx1", "i << 2'b1z"):
        binary_lanes(expr, "----")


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


def dynamic_cases():
    # Each output bit of a variable slice can be fed by several data bits.
    # The index controls the mux, so it must not appear as a data lane.
    def probe(body, lanes, missing=(), endpoint="k.d", control=True):
        report = run("module probe; " + body + " endmodule")
        actual = set()
        selectors = set()
        for c in report["connections"]:
            if not c["dest"].startswith("probe.k.") or c["source"].startswith("probe.m."):
                continue
            assert c["kind"] == "approximate", c
            source = c["source"].split(".")[1]
            if source == "sel":
                assert "source_bits" not in c and "dest_bits" not in c, c
                selectors.add(source)
                continue
            assert source == "u", (body, c)
            if "source_bits" in c:
                src, dst = c["source_bits"], c["dest_bits"]
                assert src["high"] - src["low"] == dst["high"] - dst["low"], c
                actual.update((src["low"] + i, dst["low"] + i)
                              for i in range(src["high"] - src["low"] + 1))
        assert actual == lanes, (body, actual, lanes)
        assert bool(selectors) == control, (body, selectors)
        assert gaps(report) == ({"probe." + endpoint: set(missing)} if missing else {}), (body, report["issues"])

    prefix = ("wire [1:0] i; src #(2) sel(i); wire pair_t s; src #(4) u(s.lo); "
              "src #(4) other(s.hi); ")
    single = {(j, 0) for j in range(4)}
    for expr, lanes in (("s.lo[i]", single),
                        ("s.lo[i+:2]", single | {(j+1, 1) for j in range(3)}),
                        ("s.lo[i-:2]", {(j, 1) for j in range(4)} | {(j, 0) for j in range(3)})):
        width = 1 if expr == "s.lo[i]" else 2
        probe(prefix + f"sink k({{{8-width}'b0,{expr}}});", lanes)
        probe(prefix + f"wire [{width-1}:0] v={expr}; sink k({{{8-width}'b0,v}});", lanes)
    probe("wire [1:0] i; src #(2) sel(i); wire [7:0] x; src #(8) u(x); "
          "sink k({7'b0,x[i]});", single)
    probe("wire [1:0] i; src #(2) sel(i); wire [0:7] x; src #(8) u(x); "
          "sink k({7'b0,x[i]});", {(7-j, 0) for j in range(4)})

    # A two-bit index cannot select the high field, even when the whole
    # struct is subsequently forwarded. Reversing the slice swaps bit roles.
    start = "wire [1:0] i; src #(2) sel(i); pair_t s; "
    probe(start + "wire d; src u(d); always_comb s.lo[i]=d; wire [7:0] y=s; sink k(y);",
          {(0, j) for j in range(4)}, range(4, 8))
    probe(start + "wire [1:0] d; src #(2) u(d); always_comb s.hi[i+:2]=d; sink k(s);",
          {(0, j+4) for j in range(4)} | {(1, j+5) for j in range(3)}, range(4))
    probe(start + "wire d; src u(d); always_comb s[i]=d; sink k(s);",
          {(0, j) for j in range(4)}, range(4, 8))
    probe(start + "wire d; logic clk; src u(d); always_ff @(posedge clk) s.lo[i]<=d; sink k(s);",
          set(), range(4, 8), control=False)

    # A possible driver on one lane prevents a definite error. Other lanes
    # of the same array element can still be undriven for every selection.
    for decl in ("pair_t [1:0] bank;", "pair_t bank[0:1];"):
        start = ("wire i; src sel(i); " + decl + " src #(4) other(bank[0].hi); "
                 "src #(2) u(bank[1].lo[1:0]);")
        lanes = {(0, 0), (1, 1)}
        probe(start + "sink k({4'b0,bank[i].lo});", lanes, [2, 3])
        probe(start + "wire [3:0] v=bank[i].lo; sink k({4'b0,v});", lanes, [2, 3])
        probe(start + "logic clk; logic [7:0] q; always_ff @(posedge clk) q<=bank[i]; sink k(q);",
              set(), [2, 3], endpoint="q", control=False)
    probe("wire [1:0] i; src #(2) sel(i); wire [7:0] x; src #(4) other(x[7:4]); "
          "sink k({7'b0,x[i]});", set(), [0])

    probe(prefix + "wire [1:0] v; relay m(s.lo[i+:2],v); sink k({6'b0,v});",
          single | {(j+1, 1) for j in range(3)})

    probe("wire i; src sel(i); wire [7:0] x; src #(8) u(x); "
          "sink k({4'b0,x[i*4+:4]});", {(j, j % 4) for j in range(8)})
    probe("wire [1:0] i; src #(2) sel(i); wire [7:0] x; src #(8) u(x); "
          "sink k({6'b0,x[(i*2)+1-:2]});", {(j, j % 2) for j in range(8)})

    # An unconstrained wildcard must not reintroduce the upper four bits.
    start = "wire [1:0] i; src #(2) sel(i); wire [7:0] x; src #(4) u(x[3:0]); src #(4) other(x[7:4]); "
    probe(start + "tiny k(x[i]);", single)
    probe(start + "logic v; always_comb v=x[i]; tiny k(v);", single)
    probe(start + "wire [1:0] addr; assign addr[0]=i[1]; assign addr[1]=i[0]; "
          "wire v=x[addr]; tiny k(v);", single)

    probe("wire pair_t fields; src #(8) sel(fields); wire [7:0] x; src #(8) u(x); "
          "tiny k(x[fields.lo[1:0]]);", single)

    # Even when the candidate expansion is too large, both the data and
    # the index are real dependencies.
    wide = run("module probe; wire [12:0] i; src #(13) sel(i); wire [8191:0] x; "
               "src #(8192) u(x); tiny k(x[i]); endmodule")
    assert {(c["source"].split(".")[1], c["kind"]) for c in wide["connections"]} == {
        ("sel", "approximate"), ("u", "approximate")
    }, wide["connections"]


def dynamic_masks():
    # The four output bits select between two nibbles. A result bit has
    # no possible driver exactly when both corresponding input bits lack one.
    modules = []
    missing = {}
    for mask in range(256):
        body = ["wire [7:0] data;", "wire [1:0][3:0] bank=data;"]
        for bit in range(8):
            if mask & (1 << bit):
                body.append(f"src u{bit}(data[{bit}]);")
        body += ["wire [3:0] v=bank[i];", "sink direct_in({4'b0,bank[i]});",
                 "sink copied({4'b0,v});", "logic [3:0] q; always_ff @(posedge clk) q<=bank[i];",
                 "sink after_ff({4'b0,q});"]
        modules.append(f"module m{mask}(input wire i, clk); " + " ".join(body) + " endmodule")
        bits = {bit for bit in range(4) if not mask & (0x11 << bit)}
        if bits:
            for endpoint in ("direct_in.d", "copied.d", "q"):
                missing[f"probe.m{mask}.{endpoint}"] = bits
    modules.append("module probe(input wire i,clk); "
                   + " ".join(f"m{n} m{n}(i,clk);" for n in range(256)) + " endmodule")
    report = run("\n".join(modules))
    assert gaps(report) == missing
    for c in report["connections"]:
        assert ".after_ff." not in c["dest"], c


def packed_input(expr, lanes, direct=(), controls=()):
    # Give each input lane a separate port, then check both the binding
    # and the forwarded lanes across the child.
    width = len(lanes)
    report = run(f"""
module bridge(input wire [{width-1}:0] i, output wire [{width-1}:0] o); assign o=i; endmodule
module probe;
    wire [4:0] x;
    wire [{width-1}:0] y;
    src u0(x[0]),u1(x[1]),u2(x[2]),u3(x[3]),u4(x[4]);
    bridge p({expr},y);
    {" ".join(f"tiny r{j}(y[{j}]);" for j in range(width))}
endmodule""")
    assert not report["issues"], report["issues"]
    seen = []
    selectors = []
    for row in report["connections"]:
        if not row["source"].startswith("probe.u"):
            continue
        if "source_bits" not in row:
            assert "dest_bits" not in row and row["kind"] == "approximate", row
            selectors.append((row["source"], row["dest"]))
            continue
        assert row["source_bits"] == {"low": 0, "high": 0}, row
        assert row["dest_bits"]["low"] == row["dest_bits"]["high"], row
        seen.append((row["source"], row["dest"], row["dest_bits"]["low"], row["kind"]))
    expected = []
    for bit, sources in enumerate(lanes):
        for src in sources:
            kind = "direct" if bit in direct else "approximate"
            expected.append((f"probe.u{src}.d", f"probe.p.i[{width-1}:0]", bit, kind))
            expected.append((f"probe.u{src}.d", f"probe.r{bit}.d", 0, kind))
    assert sorted(seen) == sorted(expected), (expr, seen, expected)
    select = {(f"probe.u{src}.d", f"probe.r{bit}.d") for src, bit in controls}
    select.update((f"probe.u{src}.d", f"probe.p.i[{width-1}:0]") for src, _ in controls)
    assert sorted(selectors) == sorted(select), (expr, selectors, select)


def conditional_input_cases():
    packed_input("x[4]?x[3:2]:x[1:0]", ("02", "13"), controls=((4, 0), (4, 1)))
    packed_input("{x[4]?x[3]:x[2],x[4]?x[1]:x[0]}", ("01", "23"), controls=((4, 0), (4, 1)))
    packed_input("{x[4]?x[3]:x[2],x[0]}", ("0", "23"), direct=(0,), controls=((4, 1),))
    packed_input("1'b0 ? x[3:2] : x[1:0]", ("0", "1"))
    packed_input("x[4]?x[3:2]:x[3:2]", ("2", "3"))
    packed_input("{x[4]?x[3]:x[2],x[3]?x[1]:x[0]}", ("01", "23"), controls=((4, 1), (3, 0)))


def four_state_choice_cases():
    # X and Z are distinct literal states. Neither certifies a driver.
    packed_input("x[4]?x[3:2]:2'bzz", ("2", "3"), controls=((4, 0), (4, 1)))
    packed_input("x[4]?2'bxx:x[1:0]", ("0", "1"), controls=((4, 0), (4, 1)))
    packed_input("x[4]?2'bxz:2'bxx", ("", ""), controls=((4, 0),))
    packed_input("x[4]?2'bxz:2'bxz", ("", ""))
    packed_input("1'b0 ? 2'bzz : x[3:2]", ("2", "3"))
    trace_paths("assign o=i;", "3.", inputs="[1:0]", actual="a[3]?2'bzx:2'bz0")


def constant_choice_cases():
    # Only unequal constant bits depend on the select input.
    packed_input("x[4]?2'b11:2'b00", ("", ""), controls=((4, 0), (4, 1)))
    packed_input("x[4]?4'b0101:4'b1100", ("", "", "", ""), controls=((4, 0), (4, 3)))
    packed_input("x[4]?2'b10:2'b10", ("", ""))
    packed_input("x[4]?1'b1:1'b0", ("", ""), controls=((4, 0),))
    packed_input("x[4]?2'b01:1'b1", ("", ""))
    packed_input("1'b1 ? x[3:2] : x[1:0]", ("2", "3"))


def mixed_choice_cases():
    packed_input("x[4]?x[3:2]:2'b00", ("2", "3"), controls=((4, 0), (4, 1)))
    packed_input("x[4]?2'b11:x[1:0]", ("0", "1"), controls=((4, 0), (4, 1)))
    packed_input("1'b1 ? x[3:2] : 2'b00", ("2", "3"))
    packed_input("1'b0 ? x[3:2] : 2'b00", ("", ""))


def sized_choice_cases():
    packed_input("x[4]?x[3:2]:x[1]", ("12", "3"), controls=((4, 0), (4, 1)))
    packed_input("x[4]?x[3]:x[1]", ("13", ""), controls=((4, 0),))
    packed_input("x[4]?x[3:2]:x[2]", ("2", "3"), controls=((4, 1),))
    packed_input("x[4]?x[2]:x[3:2]", ("2", "3"), controls=((4, 1),))
    packed_input("x[4]?x[3]:4'b1000", ("3", "", "", ""), controls=((4, 0), (4, 3)))
    packed_input("x[4]?x[3:1]:x[2:0]", ("01", "12"), controls=((4, 0), (4, 1)))
    packed_input("x[4]?$signed(x[3]):$signed(x[1:0])", ("03", "13"), controls=((4, 0), (4, 1)))
    packed_input("x[4]?$signed(x[3]):x[1:0]", ("03", "1"), controls=((4, 0), (4, 1)))


def uncertain_choice_cases():
    # Arithmetic reads both inputs but cannot be projected as a copy.
    # Keep its dependencies unranged without losing the other data arm.
    coarse = tuple((src, bit) for src in (0, 1, 4) for bit in (0, 1))
    packed_input("x[4]?x[3:2]:x[0]+x[1]", ("2", "3"), controls=coarse)
    packed_input("x[4]?x[0]+x[1]:x[3:2]", ("2", "3"), controls=coarse)
    packed_input("1'b0 ? x[0]+x[1] : x[3:2]", ("2", "3"))


def named_constant_choices():
    for options in ("A : A", "A : B"):
        doc = run(f"""typedef enum logic {{A=1'b0, B=1'b1}} mode_t;
module receiver(input mode_t op); endmodule
module probe;
    wire q; src u(q); receiver r(q ? {options});
endmodule""")
        assert not doc["issues"]
        assert [(r["source"], r["dest"], r["kind"]) for r in doc["connections"]] == (
            [] if options == "A : A" else [("probe.u.d", "probe.r.op", "approximate")])


def packed_inversion_cases():
    packed_input("{~x[0],x[3],1'b1,x[1]}", ("1", "", "3", "0"), direct=(0, 2))
    packed_input("{2{~x[3:2]}}", ("2", "3", "2", "3"))


if __name__ == "__main__":
    trace_cases()
    bypassed_assignment()
    transformed_inputs()
    extension_inputs()
    widened_cases()
    shift_cases()
    computed_cast_cases()
    power_of_two_division_cases()
    division_cases()
    mask_cases()
    inverted_cases()
    replication_cases()
    truncated_input_cases()
    dynamic_masks()
    dynamic_cases()
    register_cases()
    comb_cases()
    array_cases()
    port_cases()
    for mode in ("wire", "fields", "swap", "port_bits", "wire_init", "child_output", "ff_input", "ff_output"):
        masks(mode)
    packed_input("'{0:x[3],1:x[2],2:x[1],3:x[0]}", ("3","2","1","0"), direct=range(4))
    packed_inversion_cases()
    conditional_input_cases()
    constant_choice_cases()
    four_state_choice_cases()
    mixed_choice_cases()
    sized_choice_cases()
    uncertain_choice_cases()
    named_constant_choices()
