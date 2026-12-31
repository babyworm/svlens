"""Pin-level checks for arrays of module instances, including missing and conflicting words."""

import json
import subprocess
import tempfile
from collections import defaultdict
from pathlib import Path

TB = """
module tb;
    reg [7:0] a;
    wire [7:0] q;
    top dut(.*);
    initial for(integer i=0; i<256; i++) begin
        a=i; #1;
        $display("%b",q);
    end
endmodule
"""


def cases():
    # Each list is in LSB-first word order. The declared *right* index owns word 0.
    for layout, suffix, indices in (
        ("descending", "[1:0]", ("[0]", "[1]")),
        ("ascending", "[0:1]", ("[1]", "[0]")),
        ("shifted", "[8:7]", ("[7]", "[8]")),
        ("negative", "[-4:-3]", ("[-3]", "[-4]")),
        ("generated", "[2:3]", ("[3]", "[2]")),
        ("nested", "[0:1][5:4]", ("[1][4]", "[1][5]", "[0][4]", "[0][5]")),
    ):
        w = 8 // len(indices)
        words = [f"[{i+w-1}:{i}]" for i in range(0, 8, w)]
        for mode in ("sink", "source", "both", "gap", "overlap", "broadcast"):
            prefix = "gen." if layout == "generated" else ""
            s = [f"{prefix}s{i}.q" for i in range(len(indices))]
            u = [f"{prefix}u{i}.d" for i in range(len(indices))]
            body = []
            if mode in ("source", "both", "overlap"):
                body.append(f"source s{suffix}(.a(a), .q(bus));")
                s = [f"{prefix}s{idx}.q" for idx in indices]
            else:
                if mode == "gap":
                    s = s[:-1]
                if mode == "broadcast":
                    s = s[:1]
                for i, word in enumerate(words[:len(s)]):
                    body.append(f"source s{i}(a{word}, bus{word});")
            if mode == "overlap":
                body.append(f"source extra(~a{words[-1]}, bus{words[-1]});")
            if mode in ("source", "overlap"):
                for i, word in enumerate(words):
                    body.append(f"child u{i}(bus{word}, q{word});")
            else:
                bus = f"bus{words[0]}" if mode == "broadcast" else "bus"
                body.append(f"child u{suffix}(.d({bus}), .q(q));")
                u = [f"{prefix}u{idx}.d" for idx in indices]
            if prefix:
                body = ["if (1) begin : gen", *body, "end"]
            code = "\n    ".join(body)
            rtl = f"""module source(input wire [{w-1}:0] a, output wire [{w-1}:0] q);
    assign q = a;
endmodule
module child(input wire [{w-1}:0] d, output wire [{w-1}:0] q);
    assign q = d;
endmodule
module top(input wire [7:0] a, output wire [7:0] q);
    wire [7:0] bus;
    {code}
endmodule
"""
            edges = {(s[0] if mode == "broadcast" else s[i], dst)
                     for i, dst in enumerate(u) if mode == "broadcast" or i < len(s)}
            if mode == "overlap":
                edges.add((f"{prefix}extra.q", u[-1]))
            yield layout, mode, rtl, w, u, edges


def check_pins(work, mode, w, u, edges):
    subprocess.run(["yosys", "-q", "-m", "slang", "-p",
                    "read_slang --top top test.sv; flatten; write_json -noscopeinfo net.json"],
                   cwd=work, check=True)
    m = json.loads((work / "net.json").read_text())["modules"]["top"]
    nets = {name: wire["bits"] for name, wire in m["netnames"].items()}
    incoming = defaultdict(list)
    for c in m["cells"].values():
        if c["type"] == "$buf":
            for src, dst in zip(c["connections"]["A"], c["connections"]["Y"], strict=True):
                incoming[dst].append(src)
    for i, dst in enumerate(u):
        for k in range(w):
            j = k if mode == "broadcast" else i*w+k
            bus = nets["bus"][j]
            sources = [nets[src][k] for src, d in edges if d == dst]
            if sorted(incoming[bus]) != sorted(sources) or incoming[nets[dst][k]] != [bus]:
                raise ValueError(f"Unexpected {dst}[{k}] input or drivers")
            result = nets[dst[:-1]+"q"][k]
            if incoming[nets["q"][i*w+k]] != [result] or incoming[result] != [nets[dst][k]]:
                raise ValueError(f"Unexpected output of {dst}[{k}]")


def check_outputs(work, mode, w):
    subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", "test.sv", "tb.sv"],
                   cwd=work, check=True)
    values = subprocess.check_output(["vvp", "sim"], cwd=work, text=True).splitlines()
    for i, value in zip(range(256), values, strict=True):
        expected = format(i, "08b")
        if mode == "gap":
            expected = "z"*w + expected[w:]
        if mode == "overlap":
            expected = "x"*w + expected[w:]
        if mode == "broadcast":
            expected = expected[-w:] * (8//w)
        if expected != value:
            raise ValueError(f"Unexpected {i=} output {value}, expected {expected}")


if __name__ == "__main__":
    designs = pairs = vectors = 0
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "tb.sv").write_text(TB)
        for layout, mode, rtl, w, u, edges in cases():
            (root / "test.sv").write_text(rtl)
            check_pins(root, mode, w, u, edges)
            if layout != "nested":  # Icarus does not elaborate multidimensional instance arrays.
                check_outputs(root, mode, w)
                vectors += 256
            designs += 1
            pairs += len(edges)
    print(f"Checked {designs} designs, {pairs} direct pairs and {vectors} Icarus captures.")
