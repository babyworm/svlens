"""Check observable lanes, including both trace directions through a child."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Lanes(unittest.TestCase):
    def check(self, body, inputs, *, extra="", actual="x", count=4, uncertain=()):
        # One scalar source and one scalar sink per bit avoid assumptions
        # about how adjacent report ranges are merged.
        expected = {(int(i), j) for j, word in enumerate(inputs.split()) for i in word if i != "-"}
        rtl = f"""
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module stage(input wire [3:0] i{extra},output wire [3:0] o);
{body}
endmodule
module top(input wire clk,input wire [{count-1}:0] d);
wire [{count-1}:0] x;
wire [3:0] y;
""" + "".join(f"driver s{i}(clk,d[{i}],x[{i}]);\n" for i in range(count)) + (
            f"stage b({actual},y);\n") + "".join(f"load r{j}(y[{j}]);\n" for j in range(4)) + "endmodule\n"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "design.sv").write_text(rtl)
            cmd = [BINARY, "conn", "design.sv", "--top", "top", "--format", "json", "-o", "out"]
            for direction, n in (("json", 1), ("out", count), ("in", 4)):
                pairs = set()
                for k in range(n):
                    query = f"top.s{k}.q" if direction == "out" else f"top.r{k}.d"
                    args = [] if direction == "json" else ["--trace", query]
                    p = subprocess.run(cmd + args, cwd=root, capture_output=True, text=True, timeout=10)
                    self.assertEqual(p.returncode, 0, p.stderr + p.stdout)
                    if direction == "json":
                        report = json.loads((root / "out/connect_report.json").read_text())
                        for e in report["connections"]:
                            s = re.fullmatch(r"top.s(\d+)\.q", e["source"])
                            d = re.fullmatch(r"top.r(\d+)\.d", e["dest"])
                            if s and d:
                                pair = int(s[1]), int(d[1])
                                pairs.add(pair)
                                if pair[1] in uncertain:
                                    self.assertEqual(e["kind"], "approximate", e)
                    else:
                        out, rev = p.stdout.split("=== Fan-In Trace:")
                        if direction == "out":
                            pairs.update((k, int(j)) for j in re.findall(r"-> top\.r(\d+)\.d\b", out))
                        else:
                            pairs.update((int(i), k) for i in re.findall(r"<- top\.s(\d+)\.q\b", rev))
                with self.subTest(direction=direction):
                    self.assertSetEqual(pairs, expected)

    def test_variable_select(self):
        self.check("assign o={i[2:1],i[sel],i[0]};", "0 012345 1 2", extra=",input wire [1:0] sel",
                   actual="x[3:0],x[5:4]", count=6, uncertain=(1,))

    def test_nested_truncation_keeps_control_offsets(self):
        self.check("assign o={i[3],2'({1'b0,sel ? i[1:0]:i[3:2]}),i[0]};", "0 024 134 3",
                   extra=",input wire sel", actual="x[3:0],x[4]", count=5)
        self.check("assign o={i[3],2'({sel ? i[1]:i[3],i[2:1]}),i[0]};", "0 1 2 3",
                   extra=",input wire sel", actual="x[3:0],x[4]", count=5)

    def test_resolved_bus(self):
        self.check("assign o=sel?i:'z; assign o=sel?'z:{i[0],i[3:1]};",
                   "014 124 234 034", extra=",input wire sel", actual="x[3:0],x[4]", count=5, uncertain=range(4))

    def test_overlapping_writers(self):
        self.check("assign o=i; assign o={i[0],i[3:1]};", "01 12 23 03")

    def test_runtime_write_data_and_enable(self):
        for rhs in ("v & ready", "(v & ready) ? 1'b0 : 1'b1", "idx ? ready : (v & ready)", "{v & ready}"):
            rtl = """
module source(input logic clk,d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module load(input wire d); endmodule
module top(input logic clk, a, b, s);
  wire v,ready,idx;
  logic [2:0] y;
  source f(clk,a,v), g(clk,b,ready), sel(clk,s,idx);
  always_comb begin
    y = '0;
    y[idx] = RHS;
  end
  load r0(y[0]), r1(y[1]), r2(y[2]);
endmodule
""".replace("RHS", rhs)
            with self.subTest(rhs=rhs), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "design.sv").write_text(rtl)
                subprocess.run([BINARY, "conn", "design.sv", "--top", "top", "--format", "json", "-o", "out"],
                               cwd=root, check=True, capture_output=True, timeout=10)
                rows = json.loads((root / "out/connect_report.json").read_text())["connections"]
                self.assertSetEqual({(r["source"], r["dest"], r["kind"]) for r in rows},
                                    {(f"top.{s}.q", f"top.r{i}.d", "approximate")
                                     for s in ("f", "g", "sel") for i in range(2)})

    def test_bus_carry_ranges(self):
        rtl = """
module driver(output wire [31:0] q); assign q='1; endmodule
module load(input wire [31:0] d); endmodule
module top;
  wire [31:0] a,b;
  driver u(a);
  assign b=a+32'd1;
  load r(b);
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "design.sv").write_text(rtl)
            subprocess.run([BINARY, "conn", "design.sv", "--top", "top", "--format", "json", "-o", "out"],
                           cwd=root, check=True, capture_output=True, timeout=10)
            edges = json.loads((root / "out/connect_report.json").read_text())["connections"]
            pairs = set()
            for e in edges:
                self.assertEqual(e["kind"], "approximate")
                a, b = e["source_bits"], e["dest_bits"]
                self.assertEqual(a["high"] - a["low"], b["high"] - b["low"])
                pairs.update((i, i - a["low"] + b["low"]) for i in range(a["low"], a["high"] + 1))
            self.assertSetEqual(pairs, {(i, j) for i in range(32) for j in range(i, 32)})
            self.assertEqual(len(edges), 32)

    def test_scalar_function(self):
        for op in ("^", "&", "|"):
            self.check("function automatic logic f(input logic a,b); return b" + op + "a; endfunction "
                       "assign o={i[3:2],f(i[1],i[3]),i[0]};", "0 13 2 3", uncertain=(1,))

    def test_unsigned_carry_bound(self):
        self.check("assign o=i[1:0]+i[3:2];", "02 0123 0123 -", uncertain=range(4))
        self.check("assign o=i[1:0]-i[3:2];", "02 0123 0123 0123", uncertain=range(4))

    def test_carry_and_borrow(self):
        for op in ("+", "-"):
            with self.subTest(op=op):
                self.check("assign o={i[3],i[2:1]" + op + "{1'b0,i[0]},i[0]};",
                           "0 01 012 3", uncertain=(1, 2))


if __name__ == "__main__":
    unittest.main()
