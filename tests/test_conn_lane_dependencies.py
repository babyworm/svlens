"""Check observable lanes, including both trace directions through a child."""
import csv
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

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
        self.check_pairs(rtl, expected, count, 4, uncertain=uncertain)

    def check_pairs(self, rtl, expected, count, sinks, *, uncertain=(), args=(), selector=None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "design.sv").write_text(rtl)
            cmd = [BINARY, "conn", "design.sv", "--top", "top", "--format", "json", "-o", "out", *args]
            for direction, n in (("json", 1), ("out", count), ("in", sinks)):
                pairs = set()
                for k in range(n):
                    query = f"top.s{k}.q" if direction == "out" else f"top.r{k}.d"
                    trace = [] if direction == "json" else ["--trace", query]
                    p = subprocess.run(cmd + trace, cwd=root, capture_output=True, text=True, timeout=10, check=False)
                    self.assertEqual(p.returncode, 0, p.stderr + p.stdout)
                    if direction == "json":
                        report = json.loads((root / "out/connect_report.json").read_text())
                        for e in report["connections"]:
                            s = re.fullmatch(r"top.s(\d+)\.q", e["source"])
                            d = re.fullmatch(r"top.r(\d+)\.d", e["dest"])
                            if s and d:
                                pair = int(s[1]), int(d[1])
                                pairs.add(pair)
                                if pair[0] == selector:
                                    self.assertNotIn("source_bits", e)
                                    self.assertNotIn("dest_bits", e)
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

    def test_ordered_recurrences_keep_only_live_sources(self):
        root = Path(__file__).resolve().parents[1] / "bench/conn_reduction/prefix"
        rtl = (root / "prefix.sv").read_text()
        with (root / "labels.csv").open() as f:
            for case in csv.DictReader(f):
                with self.subTest(name=case["name"]):
                    expected = {(int(src), bit) for bit in range(4) for src in case[f"bit{bit}"] if src != "-"}
                    self.check_pairs(rtl, expected, 4, 4, args=("-G", "MODE=" + case["mode"]))

    def test_reductions_at_receiving_pins(self):
        bench = Path(__file__).resolve().parents[1] / "bench/conn_reduction"
        labels = json.loads((bench / "labels.json").read_text())
        expected = {(f"parity_pins.{driver}.q[{bit}:{bit}]", f"parity_pins.u_{name}.i")
                    for name, pins in labels.items() for driver, bits in pins.items() for bit in bits}
        with tempfile.TemporaryDirectory() as tmp:
            cmd = [BINARY, "conn", bench / "parity.sv", "--top", "parity_pins", "--format", "json", "-o", "out"]
            subprocess.run(cmd, check=True, cwd=tmp, capture_output=True, text=True, timeout=10)
            report = json.loads(Path(tmp, "out/connect_report.json").read_text())
            self.assertEqual(report["issues"], [])
            actual = []
            for row in report["connections"]:
                self.assertEqual(row["kind"], "approximate", row)
                self.assertEqual(row["dest_bits"], {"low": 0, "high": 0}, row)
                src = row["source_bits"]
                actual.append((row["source"].split("[")[0] + f"[{src['high']}:{src['low']}]", row["dest"]))
            self.assertCountEqual(actual, expected)
            for reverse in (False, True):
                nodes = [f"u_{name}.i" for name in labels] if reverse else ["tx.q", "cfg.q"]
                actual = []
                for node in nodes:
                    p = subprocess.run([*cmd, "--trace", "parity_pins." + node], check=True, cwd=tmp,
                                       capture_output=True, text=True, timeout=10)
                    for lhs, op, rhs in re.findall(r"(\S+) \[1b\] (->|<-) (\S+) \[1b\]", p.stdout):
                        self.assertEqual(op, "<-" if reverse else "->")
                        actual.append((rhs, lhs) if reverse else (lhs, rhs))
                self.assertCountEqual(actual, expected)

    def test_composed_bit_support(self):
        for body, expected in (
            ("assign o=i^(i>>1);", "01 12 23 3"),
            ("assign o={i[3:2],i[3:2]^i[1:0]};", "02 13 2 3"),
            ("assign o=(i+4'd3)&4'b1010;", "- 01 - 0123"),
            ("wire p=^(i&4'b1101); assign o={i[3:1],p};", "023 1 2 3"),
            ("wire [3:0] t=i^(i>>1); assign o=t^(t>>1);", "02 13 2 3"),
            ("assign o=(i>>1)&(i<<1);", "- 02 13 -"),
            ("assign o={2'b0,i[2:1]==2'd3,|i[3:1]};", "123 12 - -"),
        ):
            with self.subTest(body=body):
                self.check(body, expected)

    def test_procedural_guard_feeds_bit_graph(self):
        # The block has two targets. A key-only dependency on x must survive
        # the computed expression, but it cannot reach a cancelled lane.
        rtl = """
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module top(input wire clk,input wire [3:0] d);
wire x,y,a,b;
driver s0(clk,d[0],x),s1(clk,d[1],y),s2(clk,d[2],a),s3(clk,d[3],b);
logic enable,other;
always_comb begin
  other=a;
  if (x) enable=y; else enable=1'b0;
end
wire [1:0] fields = enable ? {a,1'b0} : {a,b};
wire [1:0] code = &fields ? 2'b11 : 2'b01;
wire [1:0] data = {enable ^ enable, enable ^ b};
load r0(fields[0]),r1(fields[1]),r2(code[0]),r3(code[1]),r4(data[0]),r5(data[1]);
endmodule
"""
        self.check_pairs(rtl, {(0, 0), (1, 0), (3, 0), (2, 1), (0, 3), (1, 3),
                               (2, 3), (3, 3), (0, 4), (1, 4), (3, 4)},
                         4, 6, uncertain=range(6), selector=0)

    def test_procedural_expression_feeds_bit_graph(self):
        rtl = """
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module top(input wire clk,input wire [2:0] d);
wire x,y,a;
driver s0(clk,d[0],x),s1(clk,d[1],y),s2(clk,d[2],a);
logic enable,other;
always_comb begin
  other=a;
  enable=1'b0;
  case (x)
    1'b1: enable=(y==1'b0);
    default: enable=1'b0;
  endcase
end
wire [1:0] flags = enable ? 2'b0 : {a,1'b1};
wire [1:0] code = &flags ? 2'b11 : 2'b01;
load r0(code[0]),r1(code[1]);
endmodule
"""
        self.check_pairs(rtl, {(0, 1), (1, 1), (2, 1)}, 3, 2, uncertain=(1,), selector=0)

    def test_shift_control_lanes(self):
        self.check("assign o=i>>{sel,1'b0};", "024 134 24 34", extra=",input wire sel",
                   actual="x[3:0],x[4]", count=5, uncertain=range(4))
        self.check("assign o=$signed(i) >>> sel;", "014 124 234 3", extra=",input wire sel",
                   actual="x[3:0],x[4]", count=5)

    def test_equal_mux_arms(self):
        # Both bindings share the low bit, so sel can only change the upper three.
        self.check("assign o=sel ? i : j;", "0 147 257 367", extra=",input wire [3:0] j,input wire sel",
                   actual="x[3:0],{x[6:4],x[0]},x[7]", count=8)
        self.check("assign o=sel ? (i & 4'b1010) : (i & 4'b1100);", "- 14 24 3",
                   extra=",input wire sel", actual="x[3:0],x[4]", count=5)

    def test_tied_input_controls_borrow(self):
        self.check("assign o=(i<4'd3)?0:(i-4'd3);", "0 01 01 01", actual="{1'b1,1'b0,x[1:0]}", count=2)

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
        for rhs, data in (
            ("v & ready", lambda v, ready, idx: v & ready),
            ("(v & ready) ? 1'b0 : 1'b1", lambda v, ready, idx: 1 ^ (v & ready)),
            ("idx ? ready : (v & ready)", lambda v, ready, idx: ready if idx else v & ready),
            ("{v & ready}", lambda v, ready, idx: v & ready),
        ):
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
                # The address also selects data. When idx is one, the
                # third expression writes ready regardless of v.
                truth = [data(x & 1, (x >> 1) & 1, x >> 2) << (x >> 2) for x in range(8)]
                expected = {(f"top.{s}.q", f"top.r{i}.d", "approximate")
                            for bit, s in enumerate(("f", "g", "sel")) for i in range(3)
                            if any((truth[x] ^ truth[x ^ (1 << bit)]) & (1 << i) for x in range(8))}
                self.assertSetEqual({(r["source"], r["dest"], r["kind"]) for r in rows}, expected)

    def test_bitwise_vectors(self):
        for op in ("^", "~^", "|", "&"):
            with self.subTest(op=op):
                self.check(f"assign o=i {op} j;", "04 15 26 37", extra=",input wire [3:0] j",
                           actual="x[3:0], x[7:4]", count=8, uncertain=range(4))

    def test_bitwise_reconvergence(self):
        for body in ("wire [3:0] t=i^j; assign o=t^j;", "wire [3:0] t=j|i; assign o=i&t;",
                     "wire [3:0] t=i&j; assign o=t|i;"):
            with self.subTest(body=body):
                self.check(body, "0 1 2 3", extra=",input wire [3:0] j",
                           actual="x[3:0], x[7:4]", count=8, uncertain=range(4))
        for body in ("assign o=(i&j)|(i&~j);", "wire [3:0] a,b; assign a=i&j; assign b=i&~j; assign o=a|b;",
                     "wire [3:0] a,b; assign a=i^j; assign b=j; assign o=a^b;"):
            with self.subTest(body=body):
                self.check(body, "0 1 2 3", extra=",input wire [3:0] j",
                           actual="x[3:0], x[7:4]", count=8, uncertain=range(4))
        self.check("assign o=(i^j)^(j^k);", "04 15 26 37", extra=",input wire [3:0] j,k",
                   actual="x[3:0], x[9:6], x[7:4]", count=10, uncertain=range(4))
        # A second driver invalidates the identity.
        self.check("wire [3:0] t=i^j; assign t=i; assign o=t^j;", "04 15 26 37",
                   extra=",input wire [3:0] j", actual="x[3:0], x[7:4]", count=8, uncertain=range(4))

    def test_repeated_pattern_with_second_writer(self):
        # The default field repeats one syntax node. Its repeated uses must
        # never be mistaken for all references to a multiply driven wire.
        self.check("wire t=j; wire [1:0] w='{default:t}; assign o={2'b0,i[1:0]^w}; assign t=k;",
                   "024 124 - -", extra=",input wire j,k", actual="x[3:0],x[2],x[4]", count=5)

    def test_tied_enable_source_order(self):
        for body in ("wire t=en&i[0]; assign o={3'b0,t|(en&i[1])};",
                     "wire t; assign o={3'b0,t|(en&i[1])}; assign t=en&i[0];"):
            with self.subTest(body=body):
                self.check(body, "- - - -", extra=",input wire en", actual="x,1'b0")

    def test_literal_stops_carry(self):
        for op, fill in (("+", "0"), ("-", "1")):
            with self.subTest(op=op):
                self.check(f"assign o=i {op} 4'd1;", "0 01 01 2",
                           actual=f"{{x[2],1'b{fill},x[1:0]}}", count=3, uncertain=range(4))

    def test_carry_stays_known_after_cut(self):
        self.check("assign o=i+4'd1;", "0 0 1 2", actual="{x[2:1],1'b0,x[0]}", count=3, uncertain=range(4))
        self.check("assign o=i-4'd1;", "0 0 1 2", actual="{x[2:1],1'b1,x[0]}", count=3, uncertain=range(4))

    def test_input_pattern_carry(self):
        self.check("assign o=i+4'd1;", "0 01 01 2", actual="'{0:x[0],1:x[1],2:1'b0,3:x[2]}",
                   count=3, uncertain=range(4))

    def test_bus_carry_ranges(self):
        for width in (32, 65, 70, 129):
            with self.subTest(width=width):
                self.check_bus_carry(width)

    def check_bus_carry(self, width):
        rtl = f"""
module driver(output wire [{width-1}:0] q); assign q='1; endmodule
module load(input wire [{width-1}:0] d); endmodule
module top;
  wire [{width-1}:0] a,b;
  driver u(a);
  assign b=a+{width}'d1;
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
            self.assertSetEqual(pairs, {(i, j) for i in range(width) for j in range(i, width)})
            self.assertEqual(len(edges), width)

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

    def check_mux(self, expr, expected, *, args=(), override="", selector=None):
        rtl = f"""
module driver(input wire clk,d,output logic q); always_ff @(posedge clk) q<=d; endmodule
module load(input wire d); endmodule
module stage #(parameter bit SEL=0)(input wire [3:0] a,output wire [1:0] y);
  assign y = {expr};
endmodule
module top #(parameter bit SEL=0)(input wire clk,input wire [3:0] d);
  wire [3:0] a;
  wire [1:0] y;
  driver s0(clk,d[0],a[0]), s1(clk,d[1],a[1]), s2(clk,d[2],a[2]), s3(clk,d[3],a[3]);
  stage #(.SEL(SEL)) b(a,y);
  {override}
  load r0(y[0]), r1(y[1]);
endmodule
"""
        self.check_pairs(rtl, expected, 4, 2, args=args, selector=selector)

    def test_parameter_mux(self):
        # The effective elaborated value must win over the declaration initializer.
        expr = "SEL ? a[3:2] : a[1:0]"
        self.check_mux(expr, {(0, 0), (1, 1)})
        with self.subTest(binding="-G"):
            self.check_mux(expr, {(2, 0), (3, 1)}, args=("-G", "SEL=1"))
        with self.subTest(binding="defparam"):
            self.check_mux(expr, {(2, 0), (3, 1)}, override="defparam b.SEL=1;")

    def test_control_bit_in_data_bus(self):
        # The selector influences both outputs without transferring its bit value.
        self.check_mux("a[3] ? a[1:0] : a[2:1]", {(0, 0), (1, 0), (1, 1), (2, 1), (3, 0), (3, 1)}, selector=3)

    def test_guarded_partial_overwrite(self):
        # Only lanes that can change from the default copy depend on sel.
        for write, expected in (
            ("t[3]=i[1];", "0 1 2 134"),
            ("t[2:1]=i[1:0];", "0 014 124 3"),
            ("t[2:1]={i[2],i[0]};", "0 014 2 3"),
        ):
            with self.subTest(write=write):
                self.check(f"logic [3:0] t; always_comb begin t=i; if(sel) {write} end assign o=t;",
                           expected, extra=",input wire sel", actual="x[3:0],x[4]", count=5)

    def test_ordered_field_updates(self):
        # The latter write wins whenever both conditions are true.
        self.check("logic [3:0] t; always_comb begin t=i; if(i[2]) t[0]=i[1]; "
                   "if(i[3]) t[0]=i[3]; end assign o=t;", "0123 1 2 3")
        self.check("logic [0:3] t; always_comb begin t=i; if(i[3]) t[1:2]=i[1:0]; "
                   "else t[1:2]=i[2:1]; end assign o=t;", "0 013 123 3")
        self.check("logic [3:0] t; always_comb begin t='0; if(i[3]) t[0]=i[1]; "
                   "if(i[3]) t[0]=i[2]; end assign o=t;", "23 - - -")

    def test_aligned_indexed_part(self):
        # A fixed low index bit preserves even and odd lanes in either direction.
        for select in ("i[{sel,1'b0} +: 2]", "i[{sel,1'b1} -: 2]"):
            with self.subTest(select=select):
                self.check("assign o={i[3]," + select + ",i[0]};", "0 024 134 3",
                           extra=",input wire sel", actual="x[3:0],x[4]", count=5)
        self.check("wire [7:0] word={j,i}; assign o=word[{sel,2'b00} +: 4];", "048 158 268 378",
                   extra=",input wire [3:0] j,input wire sel", actual="x[3:0],x[7:4],x[8]", count=9)

    def test_full_priority_and_case(self):
        # Both forms leave the upper two lanes untouched in every branch.
        for branches in (
            "if(sel[1]) t={i[3:1],i[2]}; else if(sel[0]) t={i[3:2],i[0],i[1]}; else t=i;",
            "case(sel) 2'd0: t=i; 2'd1: t={i[3:2],i[0],i[1]}; default: t={i[3:1],i[2]}; endcase",
        ):
            with self.subTest(branches=branches):
                self.check(f"logic [3:0] t; always_comb begin {branches} end assign o=t;",
                           "01245 0145 2 3", extra=",input wire [1:0] sel", actual="x[3:0],x[5:4]", count=6)

    def test_dynamic_overwrite_after_copy(self):
        # Writing a lane back to itself adds no selector dependency there.
        self.check("logic [3:0] t; always_comb begin t=i; t[sel]=i[1]; end assign o=t;",
                   "0145 1 1245 1345", extra=",input wire [1:0] sel", actual="x[3:0],x[5:4]", count=6)
        self.check("logic [3:0] t; always_comb begin t=i; t[{sel,1'b0} +: 2]=i[3:2]; end assign o=t;",
                   "024 134 2 3", extra=",input wire sel", actual="x[3:0],x[4]", count=5)

    def test_repeated_indexed_read_aliases(self):
        # Repeated actual bits make one or both index bits irrelevant.
        for actual, count, expected in (
            ("{x[1:0],x[1:0]},x[3:2]", 4, "1 012 0 012"),
            ("{x[1],x[1],x[0],x[0]},x[3:2]", 4, "0 013 0 013"),
            ("{4{x[0]}},x[2:1]", 3, "0 0 0 0"),
        ):
            with self.subTest(actual=actual):
                self.check("assign o={i[sel],i[0],i[sel],i[1]};", expected,
                           extra=",input wire [1:0] sel", actual=actual, count=count)


if __name__ == "__main__":
    unittest.main()
