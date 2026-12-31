"""Check literal SGDC paths independently of the YAML expectation syntax."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
FIXTURE = Path(__file__).parent / "conn/paired/sgdc_paths"
RTL = FIXTURE.with_suffix(".sv").read_text()
SGDC = FIXTURE.with_suffix(".sgdc").read_text()
CLOCKS = """current_design top
clock -name top.clk -period 8 -edge {0 4} -tag C1
clock -name top.a -period 16 -edge {0 8} -tag C2
sg_clock_group -asynchronous -group1 {C1} -group2 {C2}
reset -name top.b -value 0 -async
set_case_analysis -name top.u0.o -value 1
quasi_static -name top.u0.*
"""


class SgdcPaths(unittest.TestCase):
    def check(self, sgdc, *, rtl=RTL, combined=False, error=None, extra=()):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "design.sv").write_text(rtl)
            Path(tmp, "paths.sgdc").write_text(sgdc)
            cmd = [BINARY, "all" if combined else "conn", "design.sv", "--top", "top", "-o", "out", *extra]
            if combined:
                cmd.extend(["--conn-sgdc", "paths.sgdc", "--conn-format", "json",
                            "--cdc-sgdc", "paths.sgdc", "--cdc-format", "json"])
            else:
                cmd.extend(["--sgdc", "paths.sgdc", "--format", "json"])
            p = subprocess.run(cmd, cwd=tmp, text=True, capture_output=True, timeout=30)
            path = Path(tmp, "out/conn" if combined else "out", "connect_report.json")
            if error:
                self.assertEqual(p.returncode, 255, p.stderr)
                self.assertIn(error, p.stderr)
                self.assertFalse(path.exists())
                return []
            self.assertIn(p.returncode, range(255), p.stderr)
            doc = json.loads(path.read_text())
            if not combined:
                self.assertEqual(p.returncode, len(doc["issues"]))
            return doc["issues"]

    def test_literal_paths(self):
        for combined in (False, True):
            issues = self.check(SGDC.replace("current_design top\n", CLOCKS) if combined else SGDC,
                                combined=combined)
            self.assertCountEqual([i["type"] for i in issues], ["EXPECT_MISSING", "EXPECT_FORBIDDEN"])
            for i in issues:
                self.assertEqual(i["severity"], "ERROR")
                source = "u0" if i["type"] == "EXPECT_MISSING" else "u1"
                self.assertIn(f"top.{source}.o -> top.r1.i", i["detail"])

    def test_reject_ambiguous_paths(self):
        for command in ("require_path", "illegal_path"):
            for expr in ("~x", "x & w", "clk ? x : w"):
                with self.subTest(command=command, expr=expr):
                    self.check(f"{command} -from top.u0.o -to top.r0.i",
                               rtl=RTL.replace("r0(x,y)", f"r0({expr},y)"), error="uncertain path")

    def test_passthrough(self):
        chain = RTL.replace("wire x,w;", "wire x,w,m,n; tx p0(x,m),p1(m,n);").replace("r0(x,y)", "r0(n,y)")
        pair = " -from top.u0.o -to top.r0.i"
        self.assertEqual(self.check("require_path" + pair, rtl=chain), [])
        self.assertEqual(self.check("illegal_path" + pair.replace("u0", "u1"), rtl=chain), [])
        issues = self.check("illegal_path" + pair, rtl=chain)
        self.assertEqual([i["type"] for i in issues], ["EXPECT_FORBIDDEN"])
        self.assertNotIn("source", issues[0])  # No fabricated direct edge.
        missing = self.check("require_path" + pair.replace("u0", "u1"), rtl=chain)
        self.assertEqual([i["type"] for i in missing], ["EXPECT_MISSING"])
        self.assertEqual(self.check("require_path" + pair.replace("u0", "p1"), rtl=chain), [])

    def test_a_transformed_input_does_not_contest_the_output_wire(self):
        for expr in ("~i", "i & 4'b0101", "i << 1", "{2{i[1:0]}}", "$signed(i)"):
            width = 8 if expr == "$signed(i)" else 4
            rtl = f"""
module src(output wire [3:0] o); assign o='1; endmodule
module mid(input wire [3:0] i,output wire [{width-1}:0] o); assign o={expr}; endmodule
module rx(input wire [{width-1}:0] i); endmodule
module top;
  wire [3:0] x;
  wire [{width-1}:0] m;
  src u(x);
  mid p(x,m);
  rx r(m);
endmodule
"""
            direct = " -from top.p.o -to top.r.i"
            for command in ("require_path", "illegal_path"):
                with self.subTest(expr=expr, command=command):
                    issues = self.check(command + direct, rtl=rtl)
                    self.assertEqual([i["type"] for i in issues],
                                     [] if command == "require_path" else ["EXPECT_FORBIDDEN"])
                    self.check(command + direct.replace("p.o", "u.o"), rtl=rtl, error="uncertain path")
                    for contested in ("assign m[1]=x[0];", "assign m='0;", "mid p2(x,m);"):
                        self.check(command + direct, rtl=rtl.replace("rx r(m);", contested + " rx r(m);"),
                                   error="uncertain path", extra=("--no-check-drivers",))

    def test_uncertain_intermediate(self):
        middle = "module mid(input logic i,output logic o); assign o = ~i; endmodule\n"
        chain = middle + RTL.replace("wire x,w;", "wire x,w,m; mid p0(x,m);").replace("r0(x,y)", "r0(m,y)")
        for command in ("require_path", "illegal_path"):
            spec = f"{command} -from top.u0.o -to top.r0.i"
            for rtl in (chain, chain.replace("~i", "i").replace("p0(x,m)", "p0(~x,m)"),
                        RTL.replace("u1(b,w)", "u1(b,x)"),
                        RTL.replace("wire x,w;", "wire x,w; assign w=x;").replace("r0(x,y)", "r0(w,y)"),
                        RTL.replace("u1(b,w)", "u1(w,w)").replace("r0(x,y)", "r0(w,y)")):
                with self.subTest(command=command, rtl=rtl):
                    self.check(spec, rtl=rtl, error="uncertain path")

    def test_requested_source_is_one_of_several_drivers(self):
        for command in ("require_path", "illegal_path"):
            spec = f"{command} -from top.u0.o -to top.r0.i"
            for extra in ("assign x=w;", "assign x=1'b0;"):
                with self.subTest(command=command, extra=extra):
                    rtl = RTL.replace("wire x,w;", "wire x,w; " + extra)
                    self.check(spec, rtl=rtl, extra=("--no-check-drivers",), error="uncertain path")
        # A genuine upstream copy also appears next to its direct driver.
        wired = RTL.replace("wire x,w;", "wire x,w,m; tx pass(x,m);").replace("r0(x,y)", "r0(m,y)")
        self.assertEqual(self.check("require_path -from top.pass.o -to top.r0.i", rtl=wired), [])
        hit, = self.check("illegal_path -from top.pass.o -to top.r0.i", rtl=wired)
        self.assertEqual(hit["source"]["instance"], "top.pass")

    def test_contested_aliases(self):
        pair = " -from top.u0.o -to top.r0.i"
        for binding in ("wire n=x;", "wire n; assign n=x;"):
            chain = RTL.replace("wire x,w;", "wire x,w; " + binding + " wire m=n;").replace("r0(x,y)", "r0(m,y)")
            self.assertEqual(self.check("require_path" + pair, rtl=chain), [])
            for other in ("assign n=1'b1;", "assign n=a&b;", "assign n=x;", "assign m=1'b0;", "assign x=1'b0;"):
                conflict = chain.replace("tx u0", other + " tx u0")
                for command in ("require_path", "illegal_path"):
                    with self.subTest(other=other, command=command, binding=binding):
                        self.check(command + pair, rtl=conflict, error="uncertain path", extra=("--no-check-drivers",))

    def test_alias_after_passthrough(self):
        route = " -from top.u0.o -to top.r0.i"
        prefix = "wire x,w,m; tx pass(x,m);"
        for extra in ("wire n=m;", "wire n; assign n=m;", "wire a1=m; wire n=a1;"):
            rtl = RTL.replace("wire x,w;", prefix + extra).replace("r0(x,y)", "r0(n,y)")
            with self.subTest(extra=extra):
                self.assertEqual(self.check("require_path" + route, rtl=rtl), [])
                self.assertEqual(self.check("require_path" + route.replace("u0", "pass"), rtl=rtl), [])
                issue, = self.check("illegal_path" + route, rtl=rtl)
                self.assertEqual(issue["type"], "EXPECT_FORBIDDEN")
                self.assertNotIn("source", issue)
                self.assertEqual(self.check("illegal_path" + route.replace("u0", "u1"), rtl=rtl), [])
                self.check("require_path" + route, rtl=rtl.replace("rx r0", "assign n=w; rx r0"),
                           error="uncertain path")

    def test_wrapped_driver(self):
        wrapper = "module wrap(input wire i,output wire o); tx t(i,o); endmodule\n"
        rtl = wrapper + RTL.replace("tx u0(a,x),u1(b,w);", "wrap u0(a,x); tx u1(b,w);")
        for source in ("u0", "u0.t"):
            pair = f" -from top.{source}.o -to top.r0.i"
            with self.subTest(source=source):
                self.assertEqual(self.check("require_path" + pair, rtl=rtl), [])
                issue, = self.check("illegal_path" + pair, rtl=rtl)
                self.assertEqual(issue["type"], "EXPECT_FORBIDDEN")
                for bad in ("tx t(i,o),v(i,o);", "tx t(i,o); assign o=1'b0;"):
                    self.check("require_path" + pair, rtl=rtl.replace("tx t(i,o);", bad),
                               error="uncertain path", extra=("--no-check-drivers",))

    def test_whole_select_preserves_driver_checks(self):
        pair = " -from top.u0.o -to top.r0.i"
        for bounds in ("[1:0]", "[2:3]"):
            rtl = RTL.replace("logic ", f"logic {bounds} ").replace("wire ", f"wire {bounds} ")
            rtl = rtl.replace("r0(x,y)", f"r0(x{bounds},y)")
            self.assertEqual(self.check("require_path" + pair, rtl=rtl), [])
            for command in ("require_path", "illegal_path"):
                for added in ("assign x='0;", "assign x=w;"):
                    with self.subTest(bounds=bounds, command=command, added=added):
                        changed = rtl.replace("rx r0", added + " rx r0")
                        self.check(command + pair, rtl=changed, error="uncertain path", extra=("--no-check-drivers",))

    def test_scalar_pins_on_packed_lanes(self):
        rtl = """
module tx(input wire i,output wire o); assign o=i; endmodule
module rx(input wire i); endmodule
module top(input wire a,b);
  wire [2:1] x;
  wire [0:1] y;
  tx u0(a,x[2]), u1(b,x[1]);
  tx p0(x[2],y[0]), p1(x[1],y[1]);
  rx r0(y[0]),r1(y[1]);
endmodule
"""
        pair = " -from top.u0.o -to top.r0.i"
        for command in ("require_path", "illegal_path"):
            spec = command + pair
            for swapped in (False, True):
                design = rtl if not swapped else rtl.replace("r0(y[0]),r1(y[1])", "r0(y[1]),r1(y[0])")
                with self.subTest(command=command, swapped=swapped):
                    issues = self.check(spec, rtl=design)
                    expected = (["EXPECT_MISSING"] if swapped else []) if command == "require_path" else (
                        [] if swapped else ["EXPECT_FORBIDDEN"])
                    self.assertEqual([i["type"] for i in issues], expected)
            for extra in ("assign y='0;", "assign x[2]=a;", "assign y[0]=~a;", "tx v(b,y[0]);",
                          "tx v(b,{y[0]});", "assign y[0]=1'bz;"):
                with self.subTest(command=command, extra=extra):
                    self.check(spec, rtl=rtl.replace("rx r0", extra + " rx r0"),
                               extra=("--no-check-drivers",), error="uncertain path")
            self.check(spec, rtl=rtl.replace("p0(x[2]", "p0(~x[2]"), error="uncertain path")
            backdrive = "module other(input wire i); assign i=1'b0; endmodule\n"
            for flags in ((), ("--no-check-drivers",)):
                self.check(spec, rtl=backdrive + rtl.replace("rx r0", "other c(x[2]); rx r0"),
                           extra=flags, error="uncertain path")

    def test_invalid_paths(self):
        rule = "require_path -from top.u0.o -to top.r0.i"
        for text, error in (
            ("", "no require_path"), (CLOCKS, "no require_path"),
            ("current_design other\n" + rule, "current_design"),
            ("typo_path -from a -to b\n" + rule, "unsupported SGDC command"),
            ("clock -name top.clk -period invalid\n" + rule, "clock period"),
            (rule.replace("u0", "no_such"), "no_such"),
            (rule.replace("r0.i", "r0.o"), "wrong direction"),
            (rule.replace("u0.o", "u0.i"), "wrong direction"),
            (rule.replace("u0.o", "y"), "unsupported instance port"),
            (rule + "\n" + rule, "duplicate"),
            (rule + "\n" + rule.replace("require_path", "illegal_path"), "conflicting"),
        ):
            with self.subTest(text=text):
                self.check(text, error=error)
        for invalid in ("-from top.u0.o", "-from top.u0.o -from top.r0.i", "-to top.u0.o -to top.r0.i",
                        "-from top.u*.o -to top.r0.i", "-from top.u0.o[0] -to top.r0.i",
                        "-from top.u0.o -to top.r0.i -through top.mid", "-from $src -to top.r0.i"):
            self.check("current_design top\nrequire_path " + invalid, error="line 2")
        self.check(SGDC, combined=True, error="no SGDC clock declarations")
        self.assertEqual(self.check('require_path -to "top.r0.i" ' + chr(92) + '\n  -from top.u0.o ;# ok'), [])

    def test_wired_controls(self):
        spec = "require_path -from top.u0.o -to top.r0.i; illegal_path -from top.u1.o -to top.r0.i"
        self.assertEqual(self.check(spec), [])
        changed = RTL.replace("r0(x,y),r1(w,z)", "r0(w,y),r1(x,z)")
        self.assertCountEqual([i["type"] for i in self.check(spec, rtl=changed)],
                              ["EXPECT_MISSING", "EXPECT_FORBIDDEN"])
        self.check(spec, extra=("--expect", "paths.sgdc"), error="conflicts")


if __name__ == "__main__":
    unittest.main()
