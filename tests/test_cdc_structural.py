"""Check structural CDC through the public CLI against equivalent RTL forms."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
FF = "always_ff @(posedge clk_b) "


class StructuralCDC(unittest.TestCase):
    def crossings(self, body, extra=""):
        rtl = extra + """
module top(input logic clk_a, clk_b, d, other, output logic q);
    logic src;
    always_ff @(posedge clk_a) src <= d;
    """ + body + """
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sv").write_text(rtl)
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "case.sv", "--strict",
                                   "--format", "json", "-o", "out", "-q"],
                                  cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(proc.returncode, report["summary"]["violations"] + report["summary"]["cautions"])
            return sorted((c["source"], c["dest"], c["category"], c["sync_type"])
                          for c in report["crossings"])

    def violation(self, body, extra="", dest="q"):
        self.assertEqual(self.crossings(body, extra), [("top.src", "top." + dest, "VIOLATION", "none")])

    def test_fifo_review(self):
        rtl = (Path(__file__).parent / "cdc/basic/fifo_review.sv").read_text()
        edits = [
            ("", "", None),
            ("put_next ^ (put_next >> 1)", "put_next", "binary_write_pointer"),
            ("get_next = tail + 1;", "get_next = tail + 2;", "read_pointer_stride"),
            ("!vacant && !remote_clear", "!remote_clear", "empty_guard"),
            ("push && !blocked && !local_clear", "push && !local_clear", "full_guard"),
            ("bank[tail[2:0]]", "bank[0]", "fixed_read_address"),
            ("!vacant && !remote_clear", "!vacant", "clear_guard"),
            ("valid[0] <= 1'b0;", "valid[0] <= 1'b1;", "unconditional_valid"),
            ("valid[0] <= 1'b0;", "valid[0] <= 1'b1; valid[0] <= 1'b0;", None),
            ("get_next = tail + 1;", "get_next = tail + 17;", None),
            ("get_next = tail + 1;", "get_next = tail + 18;", "read_pointer_stride"),
            ("get_next ^ (get_next >> 1)", "get_next", "binary_read_pointer"),
            ("put_next = head + 1;", "put_next = head + 3;", "write_pointer_stride"),
            ("push && !blocked && !local_clear", "push && blocked && !local_clear", "full_guard"),
            ("if (remote_clear) begin", "if (local_clear) begin tail <= '0; seen <= '0; end "
             "if (remote_clear) begin", "clear_guard"),
            ("if (remote_clear) begin", "if (local_clear) begin tail <= '0; seen <= '0; valid <= '0; end "
             "if (remote_clear) begin", None),
            ("seen_b <= seen_a;", "seen_b <= seen;", None),
            ("seen == sent_b", "seen == sent_a", None),
        ]
        with_debug = (rtl.replace("logic [1:0] valid;", "logic [1:0] valid, dbg;")
                      .replace("valid[0] <=", "dbg[0] <= 1'b1; valid[0] <="))
        edits.append((rtl, with_debug, None))
        for old, new, expected in edits:
            with self.subTest(edit=old, replacement=new), tempfile.TemporaryDirectory() as tmp:
                if old:
                    self.assertEqual(rtl.count(old), 1)
                Path(tmp, "fifo.sv").write_text(rtl.replace(old, new))
                proc = subprocess.run([BINARY, "cdc", "--top", "fifo_review", "fifo.sv",
                                       "--format", "json", "-o", "out", "-q"],
                                      cwd=tmp, text=True, capture_output=True)
                self.assertNotEqual(proc.returncode, 255, proc.stderr)
                report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
                self.assertEqual(proc.returncode, report["summary"]["violations"])
                row, = [r for r in report["crossings"] if r["source"] == "fifo_review.bank"]
                self.assertEqual((row["category"], row["rule"], row["fifo_structure"]),
                                 ("VIOLATION", "Ac_cdc01", None))
                self.assertEqual(row.get("fifo_review", []), [expected] if expected else [])
                if expected:
                    self.assertNotIn("--declare", row["recommendation"])

    def test_fifo_hints_stay_local_and_survive_a_declaration(self):
        rtl = (Path(__file__).parent / "cdc/basic/fifo_review.sv").read_text()
        rtl = rtl.replace("module fifo_review (", "module fifo_review #(parameter bit BYPASS = 0) (")
        rtl = rtl.replace("!blocked", "(!blocked || BYPASS)").replace("!vacant", "(!vacant || BYPASS)")
        rtl += """
module top(input logic put_clk, get_clk, local_clear, remote_clear, push, input logic [7:0] payload);
    fifo_review ok(.*, .ready(), .result());
    fifo_review #(.BYPASS(1)) altered(.*, .ready(), .result());
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "fifo.sv").write_text(rtl)
            Path(tmp, "intent.yaml").write_text("""declarations:
  - id: example
    kind: protocol-assumed
    signal: top.altered.bank
    reason: Test reporting under an explicit assumption
""")
            for flags in ([], ["--strict"], ["--extended-checks"], ["--declare", "intent.yaml"]):
                with self.subTest(flags=flags):
                    run = subprocess.run([BINARY, "cdc", "--top", "top", "fifo.sv", *flags,
                                          "--format", "json", "-o", "out", "-q"],
                                         cwd=tmp, text=True, capture_output=True)
                    self.assertIn(run.returncode, range(1, 255), run.stderr)
                    report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
                    paths = {r["source"]: r for r in report["crossings"] if r["source"].endswith(".bank")}
                    self.assertNotIn("fifo_review", paths["top.ok.bank"])
                    row = paths["top.altered.bank"]
                    self.assertEqual(row["fifo_review"], ["full_guard", "empty_guard"])
                    self.assertIn("backpressure", row["recommendation"])
                    self.assertEqual(row["category"], "INFO" if "--declare" in flags else "VIOLATION")
                    self.assertIsNone(row["fifo_structure"])

    def test_sampled_level_edge_detector(self):
        chain = "logic a,b,c; " + FF + "begin a<=src; b<=a; c<=b; end "
        for consumer in ("assign q=b ^ c;", FF + "q<=c ^ b;",
                         "logic delay; " + FF + "delay<=c; assign q=delay ^ c;"):
            with self.subTest(consumer=consumer):
                self.assertEqual(self.crossings(chain + consumer),
                                 [("top.src", "top.a", "CAUTION", "three_ff" if "delay" in consumer else "two_ff")])
        for consumer in ("assign q=b & c;", "assign q=c;", "assign q=b ^ other;"):
            with self.subTest(consumer=consumer):
                self.assertEqual(self.crossings(chain + consumer)[0][2], "INFO")

        self.assertEqual(self.crossings(chain + FF + "q<=b & c;"),
                         [("top.src", "top.a", "INFO", "two_ff")])

    def test_event_toggle(self):
        body = ("logic a,b,c,t; always_ff @(posedge clk_a) if(d) t<=~t; " + FF +
                "begin a<=t; b<=a; c<=b; end assign q=b ^ c;")
        self.assertEqual(self.crossings(body), [("top.t", "top.a", "INFO", "two_ff")])

    def test_index_is_not_a_second_stage(self):
        self.violation("logic s1; logic [1:0] v; " + FF +
                       "begin v <= {other,d}; s1 <= src; q <= v[s1]; end", dest="s1")

    def test_logic_is_not_a_stage_copy(self):
        for expr in ("~s1", "s1 ^ 1'b1", "v[s1]"):
            with self.subTest(expr=expr):
                self.violation("logic s1; logic [1:0] v; " + FF +
                               "begin logic m; v <= {other,d}; s1 <= src; m=" + expr +
                               "; q <= m; end", dest="s1")
        self.assertEqual(self.crossings("logic s1; " + FF + "begin s1<=src; q<=~s1; end"),
                         [("top.src", "top.s1", "INFO", "two_ff")])

    def test_capture_conditions(self):
        for stmt in ("if (src) q <= other;", "q <= src ? other : q;",
                     "case (src) 1: q<=other; default: q<=d; endcase",
                     "case (other) src: q<=1; default: q<=0; endcase"):
            with self.subTest(stmt=stmt):
                self.violation(FF + stmt)

    def test_mux_controls(self):
        for stmt in ("if (src) m=d; else m=other;", "case (src) 1:m=d; default:m=other; endcase"):
            with self.subTest(stmt=stmt):
                self.violation("logic m; always_comb " + stmt + " " + FF + "q<=m;")
                self.violation("wire m; mux u(src,d,other,m); " + FF + "q<=m;",
                               "module mux(input logic src,d,other,output logic m); always_comb " +
                               stmt + " endmodule")

    def test_memory_enable(self):
        self.violation("logic mem[0:1]; " + FF + "if(src) mem[d]<=other; " + FF + "q<=mem[d];", dest="mem")

    def test_assignment_pattern(self):
        decl = "typedef struct packed {logic a,b;} pair_t; pair_t m; "
        for expr in ("'{b:other,a:src}", "'{src,other}", "{src,other}"):
            with self.subTest(expr=expr):
                self.violation(decl + "assign m=" + expr + "; " + FF + "q<=m.a;")
                self.assertFalse(self.crossings(decl + "assign m=" + expr + "; " + FF + "q<=m.b;"))
                self.violation(decl + FF + "m<=" + expr + "; assign q=m.a;", dest="m")

    def test_deep_aliases(self):
        aliases = "wire n0=src;" + "".join(f"wire n{i}=n{i-1};" for i in range(1, 32))
        self.violation(aliases + FF + "q<=n31;")

    def test_same_source_aliases(self):
        self.violation("wire m=src, n=src; " + FF + "q<=other ? m:n;")

    def test_inside(self):
        self.violation(FF + "q <= src inside {1'b1};")

    def test_local_blocking_temporary(self):
        self.violation(FF + "begin logic m; m=src; q<=m; end")
        self.violation(FF + "begin logic m; m=src; q<=m; m=other; end")
        self.assertFalse(self.crossings(FF + "begin logic m; m=src; m=other; q<=m; end"))

    def test_unreachable_writes(self):
        for body in (FF + "if(1'b0) q<=src; else q<=d;",
                     FF + "begin q<=src; q<=d; end",
                     "logic m; always_comb begin m=src; m=d; end " + FF + "q<=m;"):
            with self.subTest(body=body):
                self.assertFalse(self.crossings(body))
        self.violation(FF + "begin q<=src; if(other) q<=d; end")
        self.violation(FF + "begin q<=src; for (int i=0; i<0; i++) q<=d; end")
        self.violation("logic m; always_comb begin m=src; m=m & d; end " + FF + "q<=m;")


class TimingCDC(unittest.TestCase):
    def check_timing(self, constraints=(), phase="", waived=False, asynchronous=False, falling=False):
        case = "95_multicycle_missing_sync" if asynchronous else "92_neg_declared_divided_clock"
        fixture = Path(__file__).parent / "cdc/basic" / case
        with tempfile.TemporaryDirectory() as tmp:
            top = case[3:]
            rtl = fixture.with_suffix(".sv").read_text()
            if falling:
                rtl = rtl.replace("posedge clk_gated_b", "negedge clk_gated_b")
            Path(tmp, "top.sv").write_text(rtl)
            sdc = fixture.with_suffix(".sdc").read_text()
            for option in constraints:
                sdc += f"\n{option} -from [get_clocks clk_gated_a] -to [get_clocks clk_gated_b]\n"
            Path(tmp, "case.sdc").write_text(sdc)
            args = [BINARY, "cdc", "top.sv", "--top", top, "--strict", "--sdc", "case.sdc",
                    "--format", "all", "-o", "out", "-q"]
            if phase:
                Path(tmp, "decl.yaml").write_text("declarations:\n" + phase)
                args.extend(["--declare", "decl.yaml"])
            if waived:
                Path(tmp, "waive.yaml").write_text("waivers:\n  - id: W\n    pattern: '*.q_a'\n    reason: test\n")
                args.extend(["--waiver", "waive.yaml"])
            proc = subprocess.run(args, cwd=tmp, text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0 if waived else 1, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
            self.assertEqual(len(report["crossings"]), 1)
            row = report["crossings"][0]
            category = "WAIVED" if waived else "VIOLATION" if asynchronous else "CAUTION"
            self.assertEqual(row["category"], category)
            self.assertEqual(bool(report["unused_clock_phases"]), "matched no unique divided" in proc.stderr)
            self.assertFalse(report["unused_declarations"])
            self.assertEqual(sum(p["cautions"] for p in report["divided_clock_pairs"]), int(category == "CAUTION"))
            self.md = Path(tmp, "out/cdc_report.md").read_text()
            self.report = report
            return row

    phase = """  - id: CLK1
    kind: divided-clock
    source_domain: clk_gated_a
    dest_domain: clk_gated_b
    source_edge: posedge
    dest_edge: posedge
    offset_ps: -25
    reason: 'illustrative | waveform'
    owner: STA
"""

    def test_phase_direction_edge_and_waiver(self):
        reverse = self.phase.replace("CLK1", "REV").replace("gated_a", "gated_c").replace(
            "gated_b", "gated_a").replace("gated_c", "gated_b")
        neg = self.phase.replace("CLK1", "NEG").replace("dest_edge: posedge", "dest_edge: negedge")
        row = self.check_timing(phase=reverse + neg)
        self.assertEqual(row["timing_review"], ["phase_missing"])
        self.assertNotIn("clock_phase", row)
        self.assertEqual([p["id"] for p in self.report["unused_clock_phases"]], ["REV", "NEG"])
        row = self.check_timing(phase=self.phase + neg)
        self.assertEqual(row["clock_phase"]["offset_ps"], -25)
        self.assertEqual(row["clock_phase"]["owner"], "STA")
        self.assertEqual(row["timing_review"], ["phase_declared"])
        self.assertIn(r"illustrative \| waveform", self.md)
        self.assertEqual(self.report["divided_clock_pairs"][0]["phase_id"], "CLK1")
        row = self.check_timing(phase=neg.replace("clk_gated_b", "sdc_gen_clk_gated_b").replace("-25", "+0"),
                                falling=True)
        self.assertEqual((row["source_edge"], row["dest_edge"]), ("posedge", "negedge"))
        self.assertEqual(row["clock_phase"]["offset_ps"], 0)
        row = self.check_timing(phase=self.phase, waived=True)
        self.assertEqual(row["clock_phase"]["id"], "CLK1")
        self.assertFalse(self.report["unused_clock_phases"])

    def test_opaque_reqack_uses_the_reported_clock_relationship(self):
        fixture = Path(__file__).parent.resolve() / "cdc/basic/named_reqack_primitive.sv"
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "case.sdc").write_text(
                "create_clock -name clk_a -period 10 [get_ports clk_a]\n"
                "create_generated_clock -name clk_b -source [get_ports clk_a] -divide_by 2 [get_ports clk_b]\n")
            Path(tmp, "decl.yaml").write_text("declarations:\n" + self.phase.replace("gated_", ""))
            proc = subprocess.run([BINARY, "cdc", fixture, "--top", "named_reqack_top", "--strict",
                                   "--sdc", "case.sdc", "--declare", "decl.yaml", "--format", "json",
                                   "-o", "out", "-q"], cwd=tmp, text=True, capture_output=True)
            self.assertEqual(proc.returncode, 2, proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
        self.assertEqual([p["cautions"] for p in report["divided_clock_pairs"]], [1, 1])
        self.assertEqual([p["phase_id"] for p in report["divided_clock_pairs"]], ["CLK1", None])
        self.assertFalse(report["unused_clock_phases"])
        for row in report["crossings"]:
            self.assertEqual(row["relationship"], "divided")
            self.assertEqual((row["source_edge"], row["dest_edge"]), ("posedge", "posedge"))
            self.assertEqual("clock_phase" in row, row["source_domain"] == "clk_a")

    def test_mcp_context(self):
        setup = "set_multicycle_path 2 -setup -start"
        hold = "set_multicycle_path 0 -hold -end"
        row = self.check_timing([setup, hold], self.phase)
        self.assertEqual(row["sdc_multicycle_hold_cycles"], 0)
        self.assertEqual(row["sdc_multicycle_setup_reference"], "start")
        self.assertEqual(row["sdc_multicycle_hold_reference"], "end")
        self.assertEqual(row["timing_review"], ["phase_declared", "mcp_mixed_references"])
        self.assertIn("hold 0 cycles (-end)", self.md)
        row = self.check_timing([setup, "set_false_path", "set_max_delay 5"])
        self.assertEqual(row["timing_review"], ["phase_missing", "mcp_setup_only",
                                                "mcp_false_path_overlap", "mcp_max_delay_overlap"])
        self.assertIn("mcp_hold_only", self.check_timing([hold])["timing_review"])
        row = self.check_timing([setup, setup, hold])
        self.assertIn("mcp_ambiguous", row["timing_review"])
        self.assertIsNone(row.get("sdc_multicycle_setup_reference"))
        self.assertIsNone(row.get("sdc_multicycle_hold_reference"))
        row = self.check_timing([setup, hold.replace("-end", "-start")])
        self.assertIn("mcp_check_edges", row["timing_review"])

    def test_async_rejects_phase_and_retains_violation(self):
        row = self.check_timing(phase=self.phase.replace("gated_", ""), asynchronous=True)
        self.assertNotIn("clock_phase", row)
        self.assertEqual(len(self.report["unused_clock_phases"]), 1)
        self.assertEqual(row["sdc_multicycle_setup_reference"], "unspecified")
        self.assertEqual(row["sdc_multicycle_hold_reference"], "unspecified")
        self.assertEqual(row["timing_review"], ["mcp_reference_unspecified", "mcp_asynchronous"])


if __name__ == "__main__":
    unittest.main()
