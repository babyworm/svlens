"""Registered trace routes are dependencies across time, never combinational copies."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()


class Capture(unittest.TestCase):
    def check(self, body, mapping, actual="x", external=""):
        rtl = f"""
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module stage(input wire [3:0] i,input wire clk,output wire [3:0] o);
  logic [3:0] q; {body} assign o=q;
endmodule
module top(input wire clk,input wire [4:0] d);
  wire [3:0] x,y;
  wire c;
  driver s4(clk,d[4],c);
  stage b({actual},c,y);
  {external}
""" + "".join(f"  driver s{j}(clk,d[{j}],x[{j}]); load r{j}(y[{j}]);\n" for j in range(4)) + "endmodule\n"
        expected = {(int(s), j) for j, word in enumerate(mapping) for s in word + "4"}
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "design.sv").write_text(rtl)
            cmd = [BINARY, "conn", "design.sv", "--top", "top", "--format", "json", "-o", "out"]
            for direction, count in (("fanout", 5), ("fanin", 4)):
                pairs = set()
                for k in range(count):
                    port = f"top.s{k}.q" if direction == "fanout" else f"top.r{k}.d"
                    p = subprocess.run(cmd + ["--trace", port], cwd=tmp, text=True, capture_output=True, timeout=10)
                    self.assertIn(p.returncode, range(255), p.stderr)
                    front, back = p.stdout.split("=== Fan-In Trace:")
                    if direction == "fanout":
                        pairs.update((k, int(j)) for j in re.findall(r"-> top\.r(\d+)\.d\b", front))
                    else:
                        pairs.update((int(i), k) for i in re.findall(r"<- top\.s(\d+)\.q\b", back))
                with self.subTest(direction=direction, body=body, actual=actual):
                    self.assertEqual(pairs, expected)
            report = json.loads(Path(tmp, "out/connect_report.json").read_text())
            for row in report["connections"]:
                self.assertFalse(row["source"].startswith("top.s") and row["dest"].startswith("top.r"), row)

    def test_lanes_and_clock(self):
        self.check("always_ff @(posedge clk) q<={i[2],i[0],i[3],i[1]};", "1302")
        self.check("always_ff @(negedge clk) q<=i;", ("1", "1", "", "3"), "{x[3],1'b0,{2{x[1]}}}")
        self.check("always_ff @(posedge clk) begin q<={i[1:0],i[3:2]}; end", "2301")

    def test_unmodeled_captures_stay_conservative(self):
        for body in ("always_ff @(posedge clk) if (i[0]) q<=i;",
                     "always_ff @(posedge clk or negedge i[2]) if (!i[2]) q<=0; else q<=i;",
                     "always_ff @(posedge clk iff i[0]) q<=i;",
                     "always_ff @(posedge clk) q<=i; initial force q={4{i[3]}};",
                     "always_ff @(posedge clk) q<=i >> i[1:0];"):
            self.check(body, ["0123"] * 4)
        for signal in ("q", "o"):
            self.check("always_ff @(posedge clk) q<=i;", ["0123"] * 4,
                       external=f"initial force b.{signal}={{4{{b.i[3]}}}};")

    def test_registered_trace_never_proves_an_sgdc_copy(self):
        rtl = """
module driver(output wire [3:0] q); assign q='1; endmodule
module stage(input wire clk,input wire [3:0] i,output logic [3:0] o);always_ff @(posedge clk) o<=i; endmodule
module load(input wire [3:0] d);endmodule
module top(input wire clk);
  wire [3:0] x,y;
  driver s(x); stage b(clk,x,y); load r(y);
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "design.sv").write_text(rtl)
            for rule in ("require_path", "illegal_path"):
                Path(tmp, "check.sgdc").write_text(f"{rule} -from top.s.q -to top.r.d\n")
                p = subprocess.run([BINARY, "conn", "design.sv", "--top", "top", "--trace", "top.s.q",
                                    "--sgdc", "check.sgdc", "-o", "out"], cwd=tmp, text=True, capture_output=True)
                self.assertEqual(p.returncode, 255, p)
                self.assertIn("uncertain path", p.stderr)


if __name__ == "__main__":
    unittest.main()
