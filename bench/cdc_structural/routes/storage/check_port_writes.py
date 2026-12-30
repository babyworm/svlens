"""Exercise per-write FF support through a hierarchy of shared RAM signals."""

import argparse
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

SIGNALS = ("wr", "rd", "wa", "ra", "data", "other", "sel")
COMMON = {"wr", "wa", "data"}


def design(style, request, address, payload, *, mask_loop=False):
    leaf = """module ram(input logic b, req, we, addr, din, output logic [1:0] q);
    logic mem [0:1];
    always @(posedge b)
        if (req)
            if (we)
                mem[addr] <= din;
    assign q = {mem[1], mem[0]};
endmodule
"""
    if mask_loop:
        leaf = leaf.replace("logic mem", "logic [0:0] mem").replace(
            "mem[addr] <= din;", "for (int i=0; i<1; i++) mem[addr][i +: 1] <= din;")
    bridge = """module bridge(input logic b, req, we, addr, din, output logic [1:0] q);
    wire write_d = we;
    wire write_q = write_d;
    ram u_ram(b, req, write_q, addr, din, q);
endmodule
"""
    driver = f"""module port(input logic wr, rd, wa, ra, data, other, sel,
            output logic req, write, addr, din);
    assign write = wr;
    assign req = {request};
    assign addr = {address};
    assign din = {payload};
endmodule
"""
    declarations = ""
    if style == "ports":
        ports = f"b, {request}, wr, {address}, {payload}, q"
    else:
        ports = "b, req, write, addr, din, q"
        if style in ("producer", "wrapper"):
            declarations = """wire req, write, addr, din;
    port make(wr, rd, wa, ra, data, other, sel, req, write, addr, din);"""
        else:
            declarations = f"""wire write = wr;
    wire req = {request};
    wire addr = {address};
    wire din = {payload};"""
    consumer = "bridge" if style == "wrapper" else "ram"
    path = "sink.u_ram.mem" if style == "wrapper" else "sink.mem"
    assignments = "\n        ".join(f"{name} <= v[{i}];" for i, name in enumerate(SIGNALS))
    rtl = leaf + bridge + driver + f"""module top(input logic a, b, input logic [6:0] v, output logic [1:0] q);
    logic wr, rd, wa, ra, data, other, sel;
    always_ff @(posedge a) begin
        {assignments}
    end
    {declarations}
    {consumer} sink({ports});
endmodule
"""
    return path, rtl


def cases():
    for style in ("ports", "wires", "producer", "wrapper"):
        we = "wr" if style == "ports" else "write"
        shapes = [
            ("read", f"rd | {we}", f"{we} ? wa : ra", f"{we} ? data : other", set()),
            ("logical", f"{we} || rd", f"{we} ? wa : ra", "data", set()),
            ("gated", f"{we} & rd", f"{we} ? wa : ra", "data", {"rd"}),
            ("different", f"rd | {we}", "sel ? wa : ra", "data", {"sel", "ra"}),
            ("shared", f"rd | {we}", f"{we} ? wa : ra", "data ^ ra", {"ra"}),
            ("inverted", f"rd | {we}", f"{we} ? ra : wa", "data", {"ra"}),
        ]
        for name, req, addr, data, extra in shapes:
            need = COMMON - {"wa"} if name == "inverted" else COMMON
            path, rtl = design(style, req, addr, data, mask_loop=style == "wrapper")
            yield style + "_" + name, path, rtl, need | extra

    path, rtl = design("producer", "rd | write", "write ? wa : ra", "write ? data : other")
    # Both instances share one definition. Their write pins are independent.
    sibling = rtl.replace("port make(wr, rd, wa, ra, data, other, sel, req, write, addr, din);",
                          """wire r0, w0, a0, d0;
    port make(wr, rd, wa, ra, data, other, sel, req, write, a0, d0);
    port second(sel, rd, wa, ra, data, other, wr, r0, w0, addr, din);""")
    yield "two_producers", path, sibling, set(SIGNALS) - {"rd"}

    # A combined request does not establish which input triggered it.
    path, rtl = design("wires", "rd | write", "write ? wa : ra", "write ? data : other")
    yield "optional_write", path, rtl.replace("req, write, addr, din, q);",
                                              "req, write | sel, addr, din, q);"), set(SIGNALS)
    yield "joint_guard", path, rtl.replace("if (req)\n            if (we)",
                                           "if (req & we)"), COMMON

    # Two receivers use the same mux under different write conditions.
    # Either can reach the mux first during graph construction.
    sink = "ram sink(b, req, write, addr, din, q);"
    for reverse in (False, True):
        for first in (False, True):
            one = sink if first else sink.replace("din, q", "din, unused")
            two = f"ram second(b, req, sel, addr, din, {'unused' if first else 'q'});"
            pair = (two, one) if reverse else (one, two)
            twins = rtl.replace(sink, "wire [1:0] unused;\n    " + "\n    ".join(pair))
            yield f"twins_{reverse}_{first}", path if first else "second.mem", twins, COMMON if first else set(SIGNALS)

    path, rtl = design("wires", "rd | write", "write ? wa : ra", "write ? data : other")
    for name, value in (("addr", "write ? wa : ra"), ("din", "write ? data : other"),
                        ("req", "rd | write")):
        code = f"""wire chosen = {value};
    logic {name};
    always_comb begin
        {name} = 0;
        if (sel) {name} = chosen;
    end"""
        yield "default_" + name, path, rtl.replace(f"wire {name} = {value};", code), COMMON | {"sel"}
        loop = f"""wire chosen = {value};
    logic [1:0] lanes;
    always_comb for (int i=0; i<2; i++) lanes[i] = chosen;
    wire {name} = lanes[1];"""
        yield "loop_" + name, path, rtl.replace(f"wire {name} = {value};", loop), COMMON


def pack(rtl):
    start = rtl.index("    logic wr, rd,")
    end = rtl.index("    end\n", start) + len("    end\n")
    launch = "    logic [6:0] bundle;\n    always_ff @(posedge a) bundle <= v;\n"
    launch += "".join(f"    wire {sig} = bundle[{i}];\n" for i, sig in enumerate(SIGNALS))
    return rtl[:start] + launch + rtl[end:]


def packed_cases():
    for name, path, rtl, want in cases():
        yield name, path, pack(rtl), want


def prior_values():
    # The same address mux can feed a live data expression and held address.
    paths = [
        ("latch", "logic out; always_latch if (sel) out <= chosen;"),
        ("inferred", "logic out; always @* if (sel) out = chosen;"),
        ("incomplete", "logic out; always_comb if (sel) out = chosen;"),
        ("loop", ("logic [1:0] lanes; always_comb for (int i=0; i<2; i++) "
                  "if (sel) lanes[i] = chosen; wire out = lanes[1];")),
        ("delay", "wire out; assign #4 out = chosen;"),
        ("net_delay", "wire #4 out = chosen;"),
        ("gate_delay", "wire out; buf #4 buf_i(out, chosen);"),
        ("two_wires", "wire prior; assign #4 prior = chosen; wire out = prior;"),
    ]
    for signal, source, value in (("req", "rd", "rd | write"), ("addr", "ra", "write ? wa : ra"),
                                  ("din", "other", "write ? data : other")):
        path, template = design("wires", "1'b1", "wa", "data")
        if signal == "addr":
            template = template.replace("wire din = data;", "wire din = data ^ chosen;")
        base = {"req": "1'b1", "addr": "wa", "din": "data"}
        for kind, assignment in paths:
            code = f"wire chosen = {value};\n    " + assignment.replace("out", signal)
            rtl = template.replace(f"wire {signal} = {base[signal]};", code)
            yield f"{kind}_{signal}", path, rtl, source
            if kind == "latch":
                flat = rtl.replace("ram sink(b, req, write, addr, din, q);", """logic mem [0:1];
    always @(posedge b)
        if (req) if (write || sel) if (write) mem[addr] <= din;
    assign q = {mem[1], mem[0]};""")
                yield f"local_{signal}", "mem", flat, source


def simulate_prior(tmp, rtl, path, source):
    # Toggle only a prior read input, then close the latch before writing.
    # A delayed path has four ticks of latency and is sampled after one.
    bench = f"""module tb;
    logic a = 0, b = 0;
    logic [6:0] v;
    wire [1:0] q;
    top dut(a, b, v, q);
    initial begin
        for (int i=0; i<2; i++) begin
            v = 7'b1000000; v[{SIGNALS.index(source)}] = i[0];
            #1 a=1; #1 a=0; #6;
            v[6]=0; #1 a=1; #1 a=0; #6;
            dut.{path}[0] = 0;
            dut.{path}[1] = 0;
            v = 7'b0010001;
            #1 a=1; #1 a=0; b=1; #1 b=0; #6;
            $display("%b", q);
        end
    end
endmodule
"""
    return samples(tmp, rtl, bench)


def prove_prior(tmp, rtl, source):
    # Sample each source vector at a separate clock edge. Allow the
    # synthesized latch to settle before changing the next vector.
    (tmp / "cut.sv").write_text(rtl)
    script = ["read_slang --top top cut.sv", "prep -top top", "memory", "clk2fflogic", "opt", "check -assert"]
    for bit in (0, 1):
        read = bit << SIGNALS.index(source)
        result = (1 << bit) if source == "ra" else bit
        vectors = [read | 64] * 3 + [read] * 3
        pins = " ".join(f"-set-at {step} v {v}" for step, v in enumerate(vectors, 1))
        script.append("sat -seq 11 -set-init-zero -set a 0 -set b 0 -set v 17 "
                      "-set-at 2 a 1 -set-at 5 a 1 -set-at 8 a 1 -set-at 10 b 1 "
                      f"{pins} -prove q {result} -prove-skip 10 -verify")
    subprocess.run(["yosys", "-Qq", "-m", "slang", "-p", "; ".join(script)], cwd=tmp, timeout=30, check=True)


def samples(tmp, rtl, bench):
    (tmp / "top.sv").write_text(rtl + bench)
    subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv"],
                   cwd=tmp, timeout=20, check=True)
    result = subprocess.run(["vvp", "sim"], cwd=tmp, timeout=20, check=True, text=True, stdout=subprocess.PIPE)
    return [int(line, 2) for line in result.stdout.splitlines()]


def simulate(tmp, rtl, path):
    # Deposit both old bits independently so a disabled write is observable.
    bench = f"""module tb;
    logic a = 0, b = 0;
    logic [6:0] v;
    wire [1:0] q;
    top dut(a, b, v, q);
    initial begin
        for (int n=0; n<512; n++) begin
            v = n[6:0];
            dut.{path}[0] = n[7];
            dut.{path}[1] = n[8];
            #1 a=1; #1 a=0; #1 b=1; #1 b=0;
            #1 $display("%b", q);
        end
    end
endmodule
"""
    values = samples(tmp, rtl, bench)
    assert len(values) == 512
    return {name for i, name in enumerate(SIGNALS)
            if any(values[n] != values[n ^ (1 << i)] for n in range(len(values)))}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--yosys", action="store_true", help="Replay explicit and inferred latches with SAT")
    options = parser.parse_args()
    with TemporaryDirectory() as folder:
        witnesses = proofs = 0
        for label, target, circuit, src in prior_values():
            for variant in (circuit, pack(circuit)):
                result = simulate_prior(Path(folder), variant, target, src)
                assert result == ([1, 2] if src == "ra" else [0, 1]), (label, result)
                witnesses += 1
            if options.yosys and label.startswith(("latch_", "inferred_", "local_")):
                prove_prior(Path(folder), circuit, src)
                proofs += 2
        print(f"Confirmed {witnesses} previous-value dependencies with Icarus")
        if options.yosys:
            print(f"Checked {proofs} final values with Yosys SAT")
        for group in (cases, packed_cases):
            tp = tn = 0
            for label, target, circuit, expected in group():
                actual = simulate(Path(folder), circuit, target)
                assert actual == expected, (label, actual, expected)
                tp += len(expected)
                tn += len(SIGNALS) - len(expected)
            print(f"{group.__name__} verified {tp} live and {tn} inactive sources "
                  f"from {512 * (tp + tn) // len(SIGNALS)} write cycles")
