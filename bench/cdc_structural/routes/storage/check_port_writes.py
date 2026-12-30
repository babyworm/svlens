"""Exercise per-write FF support through a hierarchy of shared RAM signals."""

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

    # A combined request does not establish which term triggered it.
    path, rtl = design("wires", "rd | write", "write ? wa : ra", "write ? data : other")
    yield "optional_write", path, rtl.replace("req, write, addr, din, q);",
                                              "req, write | sel, addr, din, q);"), set(SIGNALS)
    yield "joint_guard", path, rtl.replace("if (req)\n            if (we)",
                                           "if (req & we)"), COMMON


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
    (tmp / "top.sv").write_text(rtl + bench)
    subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv"],
                   cwd=tmp, timeout=20, check=True)
    result = subprocess.run(["vvp", "sim"], cwd=tmp, timeout=20, check=True, text=True, stdout=subprocess.PIPE)
    samples = [int(line, 2) for line in result.stdout.splitlines()]
    assert len(samples) == 512
    return {name for i, name in enumerate(SIGNALS)
            if any(samples[n] != samples[n ^ (1 << i)] for n in range(len(samples)))}


if __name__ == "__main__":
    with TemporaryDirectory() as folder:
        tp = tn = 0
        for label, target, circuit, expected in cases():
            actual = simulate(Path(folder), circuit, target)
            assert actual == expected, (label, actual, expected)
            tp += len(expected)
            tn += len(SIGNALS) - len(expected)
        print(f"{tp} live and {tn} inactive FF pairs from {512 * (tp + tn) // len(SIGNALS)} write cycles")
