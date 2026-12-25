"""Registered trace routes are dependencies across time, never combinational copies."""
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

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
        with self.subTest(body=body, actual=actual):
            self.check_routes(rtl, expected, 5, 4)

    def check_routes(self, rtl, expected, sources, sinks, *, allow_extra=False):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "design.sv").write_text(rtl)
            cmd = [BINARY, "conn", "design.sv", "--top", "top", "--format", "json", "-o", "out"]
            p = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, timeout=10, check=False)
            self.assertIn(p.returncode, range(255), p.stderr)
            report = json.loads(Path(tmp, "out/connect_report.json").read_text())
            for direction, count in (("fanout", sources), ("fanin", sinks)):
                pairs = set()
                for k in range(count):
                    port = f"top.s{k}.q" if direction == "fanout" else f"top.r{k}.d"
                    p = subprocess.run(cmd + ["--trace", port], cwd=tmp, text=True, capture_output=True, timeout=10, check=False)
                    self.assertIn(p.returncode, range(255), p.stderr)
                    front, back = p.stdout.split("=== Fan-In Trace:")
                    if direction == "fanout":
                        pairs.update((k, int(j)) for j in re.findall(r"-> top\.r(\d+)\.d\b", front))
                    else:
                        pairs.update((int(i), k) for i in re.findall(r"<- top\.s(\d+)\.q\b", back))
                with self.subTest(direction=direction):
                    if allow_extra:
                        self.assertLessEqual(expected, pairs)
                    else:
                        self.assertEqual(pairs, expected)
                    self.assertEqual(report, json.loads(Path(tmp, "out/connect_report.json").read_text()))
            for row in report["connections"]:
                self.assertFalse(re.fullmatch(r"top\.s\d+\.q", row["source"]) and row["dest"].startswith("top.r"), row)

    def test_lanes_and_clock(self):
        self.check("always_ff @(posedge clk) q<={i[2],i[0],i[3],i[1]};", "1302")
        self.check("always_ff @(negedge clk) q<=i;", ("1", "1", "", "3"), "{x[3],1'b0,{2{x[1]}}}")
        self.check("always_ff @(posedge clk) begin q<={i[1:0],i[3:2]}; end", "2301")

    def test_fifo_mask_through_registered_reader(self):
        # Both addresses and enables affect the mask. A payload bit can
        # affect readiness only if it also controls which word is sent.
        for select, payload in (("sel", set()), ("sel ^ i[2]", {2})):
            rtl = f"""
typedef struct packed {{logic [1:0] data, mask;}} word_t;
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module fifo(input wire clk,en,ren,input wire [1:0] addr,addr2,input wire [3:0] i,output wire [3:0] o);
  logic [3:0][3:0] storage;
  always_ff @(posedge clk) if (en) storage[addr] <= i;
  assign o=ren ? storage[addr2] : '0;
endmodule
module mux(input wire [3:0] i,input wire sel,output wire [3:0] o);
  assign o=({select}) ? i : '0;
endmodule
module reader(input wire clk,input wire word_t word,output logic ready);
  logic [1:0] shadow;
  always_ff @(posedge clk) begin
    shadow <= word.data;
    ready <= ~&word.mask;
  end
endmodule
module wrapper(input wire clk,input wire word_t word,output wire ready);
  reader child(clk,word,ready);
endmodule
module top(input wire clk,input wire [10:0] d);
  wire [10:0] x; wire [3:0] y,z; wire ready;
  {''.join(f'driver s{k}(clk,d[{k}],x[{k}]);' for k in range(11))}
  fifo f(clk,x[4],x[5],x[7:6],x[9:8],x[3:0],y);
  mux m(y,x[10],z);
  wrapper w(clk,z,ready);
  load r0(ready);
endmodule
"""
            with self.subTest(select=select):
                self.check_routes(rtl, {(s, 0) for s in {0, 1, *range(4, 11)} | payload}, 11, 1)

    def test_word_write_to_wider_output_keeps_upper_lanes(self):
        for index in ("1", "sel"):
            rtl = f"""
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module stage(input wire clk,sel,input wire [3:0] i,output logic [1:0][3:0] q);
  always_ff @(posedge clk) q[{index}] <= i;
endmodule
module top(input wire clk,sel,input wire [3:0] d);
  wire [3:0] x; wire [7:0] y;
  {''.join(f'driver s{k}(clk,d[{k}],x[{k}]);' for k in range(4))}
  stage st(clk,sel,x,y);
  {''.join(f'load r{k}(y[{k}]);' for k in range(8))}
endmodule
"""
            offsets = (4,) if index == "1" else (0, 4)
            with self.subTest(index=index):
                self.check_routes(rtl, {(k, k + off) for off in offsets for k in range(4)}, 4, 8, allow_extra=True)

    def test_wider_parent_net_used_as_selectors(self):
        for signed, high in (("signed", {(1, 2), (1, 3)}), ("unsigned", set())):
            for decl, order in (("[3:0]", range(4)), ("[0:3]", reversed(range(4)))):
                rtl = f"""
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module stage(input wire clk,input wire [1:0] i,output logic {signed} [1:0] q);
  always_ff @(posedge clk) q <= i;
endmodule
module top(input wire clk,flag,input wire [1:0] d);
  wire [1:0] x; wire {decl} y;
  driver s0(clk,d[0],x[0]), s1(clk,d[1],x[1]);
  stage b(clk,x,y);
  {''.join(f"wire t{j}=y[{k}] ? flag : 1'b0; load r{j}(t{j});" for j, k in enumerate(order))}
endmodule
"""
                with self.subTest(signed=signed, decl=decl):
                    self.check_routes(rtl, {(0, 0), (1, 1)} | high, 2, 4)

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

    def test_same_handshake_depth_different_payload_hold(self):
        rtl = """
module source(input wire [7:0] d,output wire [7:0] q);assign q=d;endmodule
module sink(input wire [7:0] d);endmodule
module top(input logic clk_a,clk_b,rst_n,send,aux,input logic [7:0] d);
  wire [7:0] data,good,bad;
  source src(d,data);
  held_4phase stable(clk_a,clk_b,rst_n,send,aux,data,good,);
  run_early_load early(clk_a,clk_b,rst_n,send,aux,data,bad,);
  sink a(good), b(bad);
endmodule
"""
        fixture = Path(__file__).resolve().parent / "cdc/hold/payload_hold.sv"
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "top.sv").write_text(rtl)
            proc = subprocess.run(
                [BINARY, "all", "top.sv", fixture, "--top", "top", "-o", "out", "--conn-format", "json",
                 "--conn-trace", "top.src.q", "--cdc-format", "json", "--cdc-extended-checks"],
                cwd=tmp, capture_output=True, text=True, timeout=15, check=False,
            )
            self.assertIn(proc.returncode, range(255), proc.stderr)
            for sink in ("a", "b"):
                self.assertIn(f"-> top.{sink}.d ", proc.stdout)
            rows = json.loads(Path(tmp, "out/cdc/cdc_report.json").read_text())["crossings"]
            for name, verdict, rule in (("stable", "proven", "Ac_cdc01"), ("early", "violated", "Ac_cdc15")):
                chain = [r for r in rows if r["dest"] == f"top.{name}.r1" and r["rule"] == "Ac_cdc01"]
                self.assertEqual([r["sync_stages"] for r in chain], [2])
                payload = [r for r in rows if r["dest"] == f"top.{name}.data_b" and r["rule"] == rule]
                self.assertEqual([r["hold_check"]["status"] for r in payload], [verdict])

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
                                    "--sgdc", "check.sgdc", "-o", "out"], cwd=tmp, text=True, capture_output=True, check=False)
                self.assertEqual(p.returncode, 255, p)
                self.assertIn("uncertain path", p.stderr)


if __name__ == "__main__":
    unittest.main()
