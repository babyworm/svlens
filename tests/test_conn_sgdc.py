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
reset -name top.b -value 0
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

    def test_wired_controls(self):
        spec = "require_path -from top.u0.o -to top.r0.i; illegal_path -from top.u1.o -to top.r0.i"
        self.assertEqual(self.check(spec), [])
        changed = RTL.replace("r0(x,y),r1(w,z)", "r0(w,y),r1(x,z)")
        self.assertCountEqual([i["type"] for i in self.check(spec, rtl=changed)],
                              ["EXPECT_MISSING", "EXPECT_FORBIDDEN"])
        self.check(spec, extra=("--expect", "paths.sgdc"), error="conflicts")


if __name__ == "__main__":
    unittest.main()
