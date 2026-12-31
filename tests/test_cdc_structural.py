"""Check structural CDC through the public CLI against equivalent RTL forms."""
import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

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

    def check_lanes(self, fixture):
        root = Path(__file__).resolve().parents[1] / "bench/cdc_structural" / fixture
        with (root / "labels.csv").open() as file:
            labels = {("top." + src, "top." + row["capture"]): int(row[src])
                      for row in csv.DictReader(file) for src in ("lo_q", "hi_q")}
        self.assertEqual((len(labels), sum(labels.values())), (16, 8))
        for flags in ([], ["--extended-checks"]):
            with tempfile.TemporaryDirectory() as tmp:
                cmd = [BINARY, "cdc", "--top", "top", root / "lanes.sv", "--sdc", root.parent / "clocks.sdc",
                       "--strict", "--format", "json", "-q", "-o", tmp, *flags]
                run = subprocess.run(cmd, check=False, capture_output=True, text=True, timeout=30)
                self.assertIn(run.returncode, range(255), run.stderr)
                rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
            for pair, live in labels.items():
                with self.subTest(pair=pair, flags=flags):
                    alerts = [r["category"] for r in rows
                              if (r["source"], r["dest"]) == pair and r["rule"] == "Ac_cdc01"
                              and r["category"] in ("CAUTION", "VIOLATION")]
                    self.assertEqual(alerts, ["VIOLATION"] if live else [])

    def test_fixed_array_reductions_only_alert_on_live_lanes(self):
        self.check_lanes("reductions")

    def test_bit_counts_only_alert_on_live_lanes(self):
        self.check_lanes("counts")

    def task_variants(self, labels_file, rtl, stages, count=10):
        root = Path(__file__).resolve().parents[1] / "bench/cdc_structural/tasks"
        with (root / labels_file).open() as file:
            labels = list(csv.DictReader(file))
        self.assertEqual([int(row["mode"]) for row in labels], list(range(count)))
        for label in labels:
            with tempfile.TemporaryDirectory() as tmp:
                cmd = [BINARY, "cdc", "--top", "top", root / rtl, "--sdc", root.parent / "clocks.sdc",
                       "-G", f"MODE={label['mode']}", "--strict", "--format", "json", "-q", "-o", tmp]
                if stages:
                    cmd.extend(["-G", f"STAGES={stages}"])
                run = subprocess.run(cmd, check=False, capture_output=True, text=True, timeout=30)
                self.assertIn(run.returncode, range(255), run.stderr)
                rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
                actual = [(r["source"], r["dest"].split(".")[-1], r["category"], r["sync_type"]) for r in rows]
            yield label, run.returncode, actual

    def check_task_forwarding(self, labels, rtl, count=10):
        for stages in (1, 2):
            for label, code, actual in self.task_variants(labels, rtl, stages, count):
                with self.subTest(label=label, stages=stages):
                    status = ("VIOLATION", "none") if stages == 1 else ("INFO", "two_ff")
                    expected = [("top.src", "first", *status)] if label["driver"] == "src" else []
                    self.assertEqual(actual, expected)
                    self.assertEqual(code, int(label["driver"] == "src" and stages == 1))

    def test_task_selected_lanes_preserve_the_crossing_and_sync_depth(self):
        self.check_task_forwarding("labels.csv", "lanes.sv")

    def test_task_nested_inputs_preserve_the_crossing_and_sync_depth(self):
        self.check_task_forwarding("nested.csv", "nested.sv")
        self.check_task_forwarding("named.csv", "named.sv", 2)

    def test_task_nested_outputs_preserve_the_crossing_and_sync_depth(self):
        self.check_task_forwarding("output.csv", "output.sv", 4)

    def test_task_nested_logic_is_not_a_clean_two_stage_copy(self):
        for body in ("r = x ^ side;", "if (side) r = x; else r = 1'b0;"):
            with self.subTest(body=body):
                rows = self.crossings(f"""
                    logic side, first;
                    always_ff @(posedge clk_b) side <= other;
                    task automatic inner(input logic x, output logic r); {body} endtask
                    task automatic outer(input logic a, b, output logic z); inner(a, z); endtask
                    always_ff @(posedge clk_b) begin
                        logic tmp;
                        outer(src, side, tmp);
                        first <= tmp;
                    end
                    always_ff @(posedge clk_b) q <= first;
                """)
                self.assertEqual(rows, [("top.src", "top.first", "CAUTION", "two_ff")])

    def test_task_locals_keep_raw_taps_separate_from_two_stage_copies(self):
        for label, code, actual in self.task_variants("locals.csv", "locals.sv", None):
            with self.subTest(label=label):
                expected = []
                if label["first"] == "src":
                    expected.append(("top.src", "first", "INFO", "two_ff"))
                if label["raw"] == "src":
                    expected.append(("top.src", "raw", "VIOLATION", "none"))
                self.assertCountEqual(actual, expected)
                self.assertEqual(code, int(label["raw"] == "src"))

    def test_task_masks_do_not_create_glitch_alerts_on_blocked_inputs(self):
        root = Path(__file__).resolve().parents[1] / "bench/cdc_structural/tasks"
        with (root / "masks.csv").open() as file:
            live = [row["target"] for row in csv.DictReader(file) if row["driver"] == "src"]
        self.assertEqual(live, ["raw_and", "raw_or"])
        for flags in ([], ["--extended-checks"]):
            with self.subTest(flags=flags), tempfile.TemporaryDirectory() as tmp:
                cmd = [BINARY, "cdc", "--top", "top", root / "masks.sv", "--sdc", root.parent / "clocks.sdc",
                       "--strict", "--format", "json", "-q", "-o", tmp, *flags]
                run = subprocess.run(cmd, check=False, capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, len(live), run.stderr)
                rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
                alerts = [(r["source"], r["dest"], r["category"]) for r in rows
                          if r["category"] in ("VIOLATION", "CAUTION")]
                self.assertCountEqual(alerts, [("top.src", "top." + dest, "VIOLATION") for dest in live])

    def test_task_unknown_masks_do_not_hide_possible_crossings(self):
        for mask in ("1'bx", "1'bz"):
            with self.subTest(mask=mask):
                rows = self.crossings(f"""
                    logic first;
                    task automatic capture(input logic x);
                        logic tmp;
                        tmp = x & {mask};
                        first <= tmp;
                    endtask
                    always_ff @(posedge clk_b) capture(src);
                    always_ff @(posedge clk_b) q <= first;
                """)
                self.assertEqual(rows, [("top.src", "top.first", "CAUTION", "two_ff")])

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

    FIFO = """
module gray_of(input logic [3:0] n, output logic [3:0] g); assign g = n ^ (n >> 1); endmodule
module top(input logic wclk, rclk, wrst_n, rrst_n, put, get, clear, input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mem[8];
  logic [3:0] wb, wn, wgn, wg, rb, rn, rg, w1, w2, r1, r2;
  wire full = (wb ^ (wb >> 1)) == {~r2[3:2], r2[1:0]}, push = put & ~full;
  wire empty = rg == w2, pop = get & ~empty;
  assign wn = wb + push;
  assign wgn = wn ^ (wn >> 1);
  always_ff @(posedge wclk or negedge wrst_n)
    if (!wrst_n) begin wb <= 0; wg <= 0; end
    else begin wb <= wn; wg <= wgn; end
  always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) {r2, r1} <= 0; else {r2, r1} <= {r1, rg};
  always_ff @(posedge wclk) if (push) mem[wb[2:0]] <= d;
  assign rn = rb + pop;
  always_ff @(posedge rclk or negedge rrst_n)
    if (!rrst_n) begin rb <= 0; rg <= 0; end
    else begin rb <= rn; rg <= rn ^ (rn >> 1); end
  always_ff @(posedge rclk or negedge rrst_n) if (!rrst_n) {w2, w1} <= 0; else {w2, w1} <= {w1, wg};
  always_ff @(posedge rclk) if (pop) q <= mem[rb[2:0]];
endmodule
"""

    def fifo_rows(self, *edits, reset="wrst_n", args=(), sgdc=""):
        """The rows by their source after some edits. `sgdc` declares resets."""
        rtl = self.FIFO
        for old, new in edits:
            self.assertEqual(rtl.count(old), 1, old)
            rtl = rtl.replace(old, new)
        rtl = rtl.replace("wrst_n", reset)
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "fifo.sv").write_text(rtl)
            if sgdc:
                Path(tmp, "fifo.sgdc").write_text("clock -name wclk\nclock -name rclk\n" + sgdc)
                args = (*args, "--sgdc", "fifo.sgdc")
            run = subprocess.run([BINARY, "cdc", "--top", "top", "fifo.sv", "--format", "json", "-o", "out", "-q",
                                  *args], cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(run.returncode, 255, run.stderr)
            return {r["source"]: r for r in json.loads(Path(tmp, "out/cdc_report.json").read_text())["crossings"]}

    def fifo(self, *edits, **options):
        """The verdicts of the storage, the read pointer and the write pointer after some edits."""
        rows = self.fifo_rows(*edits, **options)
        self.assertEqual(sorted(rows), ["top.mem", "top.rg", "top.wg"])
        return [(rows[f"top.{name}"]["category"], rows[f"top.{name}"]["rule"]) for name in ("mem", "rg", "wg")]

    def pointers(self, *edits, **options):
        """Those of the pointers alone. No register reads the storage: without a proof of both, svlens searches long for
        a change of the data in it."""
        rows = self.fifo_rows(*edits, ("always_ff @(posedge rclk) if (pop) q <= mem", "assign q = mem"), **options)
        self.assertNotIn("top.mem", rows)
        return [(rows[f"top.{name}"]["category"], rows[f"top.{name}"]["rule"]) for name in ("rg", "wg")]

    COUNT = "assign wn = wb + push;"
    CODE = "assign wgn = wn ^ (wn >> 1);"
    CLEAR = "if (!wrst_n) begin wb <= 0; wg <= 0; end"
    LOAD = "else begin wb <= wn; wg <= wgn; end"
    NOTE = "Whether the storage can be written while the FIFO is full could not be determined"

    def test_pointer_code_in_any_style(self):
        info = ("INFO", "Ac_cdc01")
        for edits in ((),
                      ((self.COUNT, "always_comb wn = wb + push;"),),
                      ((self.COUNT, "always @* begin wn = wb; if (push) wn = wb + 1; end"),),
                      ((self.COUNT, "assign wn = push ? wb + 1'b1 : wb;"),),
                      ((self.COUNT, "assign wn = wb - {4{push}};"),),
                      ((self.CODE, "assign wgn = {wn[3], wn[3:1] ^ wn[2:0]};"),),
                      ((self.CODE, "always_comb for (int i = 0; i < 4; i++) wgn[i] = ^2'(wn >> i);"),),
                      ((self.CODE, "gray_of code(.n(wn), .g(wgn));"),),
                      # one edge after the count
                      ((self.CODE, "assign wgn = wb ^ (wb >> 1);"),),
                      ((self.LOAD, "else if (put && !full) begin wb <= wb + 1; wg <= (wb + 4'd1) ^ ((wb + 4'd1) >> 1); end"),),
                      # an enable that depends on the count through too much logic to follow
                      ((self.COUNT, "always_comb wn = wb + push;"), ("put & ~full;", "put & ~full & ^product;"),
                       ("  wire full", "  logic [31:0] a, b; always_ff @(posedge wclk) {a, b} <= {a, b, d};\n"
                                       "  wire [31:0] product = a * b * ({8{wb}} | 1);\n  wire full")),
                      # the same enable in two forms
                      ((self.COUNT, "always_comb wn = wb + 4'd1;"),
                       (self.LOAD, "else begin if (push & get | push & clear) wb <= wn; "
                                   "if (push & (get | clear)) wg <= wgn; end")),
                      # without a binary register
                      ((self.COUNT, "always_comb for (int i = 0; i < 4; i++) wb[i] = ^(wg >> i); " + self.COUNT),
                       (self.CLEAR, "if (!wrst_n) wg <= 0;"), (self.LOAD, "else wg <= wgn;"))):
            with self.subTest(edits=edits):
                self.assertEqual(self.fifo(*edits), [info] * 3)

    def test_pointer_that_can_jump(self):
        jumps = [("INFO", "Ac_cdc01"), ("CAUTION", "Ac_cdc04")]
        self.assertEqual(self.fifo((self.COUNT, "always_comb wn = wb + 2 * push;")), [("VIOLATION", "Ac_cdc01"), *jumps])
        comb = (self.COUNT, "always_comb wn = wb + push;")
        for edits in (((self.COUNT, "always_comb wn = wb + 2 * push;"),),
                      ((self.COUNT, "always_comb wn = wb == 11 ? 4'd0 : wb + push;"),),
                      (comb, (self.CODE, "always_comb wgn = wn;")),
                      (comb, (self.CODE, "always_comb wgn = wn ^ (wn >> 2);")),
                      (comb, (self.CODE, "assign wgn = {wn[3] ^ d[0], wn[3:1] ^ wn[2:0]};")),
                      (comb, (self.CODE, "assign wgn = {wn[3] ^ &{get, clear, d}, wn[3:1] ^ wn[2:0]};")),
                      # the code follows two edges later, in some branches only, or from another start
                      (comb, (self.CODE, "logic [3:0] wo; always_ff @(posedge wclk or negedge wrst_n) "
                                         "if (!wrst_n) wo <= 0; else wo <= wb; assign wgn = wo ^ (wo >> 1);")),
                      (comb, (self.LOAD, "else begin wb <= wn; if (d[0]) wg <= wgn; end")),
                      (comb, (self.CLEAR, "if (!wrst_n) begin wb <= 0; wg <= 3; end")),
                      (comb, (self.CLEAR, "if (!wrst_n) wb <= 0;")),
                      # a clear or a load changes several bits
                      (comb, (self.LOAD, "else if (clear) begin wb <= 0; wg <= 0; end " + self.LOAD)),
                      (comb, ("@(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb",
                              "@(posedge wclk or posedge stop)\n    if (stop) begin wb"),
                       ("  assign wgn", "  wire stop = ~wrst_n | wb == 11;\n  assign wgn")),
                      (comb, ("@(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb",
                              "@(posedge wclk or negedge up)\n    if (!up) begin wb"),
                       ("  assign wgn", "  logic up; always_ff @(posedge wclk or negedge wrst_n) "
                                        "if (!wrst_n) up <= 0; else up <= wb != 11;\n  assign wgn")),
                      # a reset that sets nothing, or never comes
                      (comb, (self.CLEAR, "if (!wrst_n) begin wb <= wb; wg <= wg; end")),
                      (comb, ("@(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb",
                              "@(posedge wclk or negedge up)\n    if (!up) begin wb"),
                       ("  assign wgn", "  logic up; always_ff @(posedge wclk or negedge wrst_n) "
                                        "if (!wrst_n) up <= 1; else up <= 1;\n  assign wgn")),
                      # an initial block that waits, or another clock, writes them, too
                      (comb, ("always_ff @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb",
                              "initial #57 wg = 5; always @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb")),
                      (comb, ("always_ff @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb <= 0; wg <= 0; end\n"
                              "    else", "initial begin wb = 0; wg = 0; end always @(posedge wclk or posedge rclk)"))):
            with self.subTest(edits=edits):
                self.assertEqual(self.pointers(*edits), jumps)

    def test_what_decides_about_the_reset_of_a_pointer(self):
        reset = "always_ff @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb"
        flop = "always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) "
        cells = ("module gray_of", "interface tap; logic [3:0] n; endinterface\n"
                                   "primitive both(output o, input a, b); table 1 1 : 1; 0 ? : 0; ? 0 : 0; endtable endprimitive\n"
                                   "module pad(inout wire io, output logic o); assign o = io; endmodule\n"
                                   "module gray_of")
        for signals, category in (
                ("wire up, stop = ~up; buf(up, wrst_n);", "INFO"),
                ("wire stop; or(stop, clear, ~wrst_n);", "INFO"),
                ("wire pad = wrst_n ? 1'bz : 1'b0, stop = ~pad; pullup(pad);", "INFO"),
                ("wire up, stop = ~up; vendor_sync sync(.clk(wclk), .d(wrst_n), .q(up));", "INFO"),
                ("wire up, stop = ~up; vendor_sync sync(.clk(wclk), .d(wrst_n), .q(up), .nc()); vendor_ram other(.a(wb));", "INFO"),
                ("wire pin = wrst_n, up, stop = ~up; pad in(.io(pin), .o(up));", "INFO"),
                ("wire undriven, stop = ~wrst_n | undriven;", "INFO"),
                # Simulation calls that slang does not know drive nothing.
                ('initial begin $vendorDumpfile("a"); if (put) $vendorDumpvars(0, top); $vendorDumpon; end '
                 "task dump(); int n; $vendorDumpoff; endtask always @(clear) dump(); "
                 "wire up, undriven, stop = ~up | undriven; vendor_sync sync(.clk(wclk), .d(wrst_n), .q(up));", "INFO"),
                ("logic up; wire stop = ~up; always_latch if (!wclk) up = wrst_n;", "INFO"),
                ("logic half = 0, up; wire stop = ~up; always_ff @(posedge wclk) half <= ~half; "
                 "always_ff @(posedge half or negedge wrst_n) if (!wrst_n) up <= 0; else up <= 1;", "INFO"),
                # The pointer decides, too: through logic that is not modelled,
                ("wire last, stop = ~wrst_n | last; and(last, wb[3], wb[1], wb[0]);", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; both gate(last, wb[3], wb[1]);", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.a(wb[3]), .b(wb[1]), .y(last));", "CAUTION"),
                ("wire pin = wb == 11, last, stop = ~wrst_n | last; pad in(.io(pin), .o(last));", "CAUTION"),
                # through a module without a definition whose pins do not name the pointer, or not what it drives,
                ("tap t(); assign t.n = wb; wire last, stop = ~wrst_n | last; vendor_and gate(.a(t), .y(last));", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.y(last), .*);", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.*);", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.a(wb)); assign last = gate.y;", "CAUTION"),
                ("vendor_and gate(.a(wb)); wire last = gate.y, stop = ~wrst_n | last;", "CAUTION"),
                (f"logic last; wire stop = ~wrst_n | last; vendor_and gate(.a(wb)); {flop} last <= 0; else last <= gate.y;",
                 "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.a(wb)); pad in(.io(gate.y), .o(last));", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.a(wb)); vendor_buf two(.a(gate.y), .y(last));", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.y(last)); assign gate.a = wb;", "CAUTION"),
                ("wire last, stop = ~wrst_n | last, pin = wb[3]; vendor_and gate(.y(last)); pad out(.io(pin), .o(gate.a));",
                 "CAUTION"),
                ("wire last, m, stop = ~wrst_n | last; vendor_and gate(.a(m), .y(last)); vendor_buf two(.*);", "CAUTION"),
                ("vendor_and gate(.a(wb)); function automatic logic y(); return gate.y; endfunction "
                 "wire last = y() ? 1'bz : 1'b0, stop = ~wrst_n | last; pullup(last);", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.y(last)); "
                 "task show(input v); $vendorDumpon; gate.a = v; endtask always @(wb) show(wb[3]);", "CAUTION"),
                ("wire last, stop = ~wrst_n | last; vendor_and gate(.y(last)); "
                 "function automatic logic show(input v); gate.a = v; return v; endfunction wire seen = show(wb[3]);",
                 "CAUTION"),
                # behind a block that slang rejects for such a call,
                ("logic last; wire stop = ~wrst_n | last; always_ff @(posedge wclk) begin last <= wb == 11; $vendorDumpon; end",
                 "CAUTION"),
                ("logic last; wire stop = ~wrst_n | last; task mark(); last <= wb == 11; endtask "
                 "always_ff @(posedge wclk) begin mark(); $vendorDumpon; end", "CAUTION"),
                ("wire [3:0] code = wg; wire last, stop = ~wrst_n | last; alias last = code[2];", "CAUTION"),
                ("wire last = wb[3] ? 1'bz : 1'b0, stop = ~wrst_n | last; pullup(last);", "CAUTION"),
                ("wire last = 1'bz, stop = ~wrst_n | last; assign last = wb[3] ? wb[1] : 1'bz;", "CAUTION"),
                ("wire stop = ~wrst_n | $countones(wb) == 3;", "CAUTION"),
                ("real level; always_ff @(posedge wclk) level <= wb; wire last = level == 11 ? 1'bz : 1'b0, "
                 "stop = ~wrst_n | last; pullup(last);", "CAUTION"),
                ("function automatic logic is_ten(int n); is_ten = 0; for (int i = 0; i < n; i++) is_ten = i == 10; "
                 "endfunction wire stop = ~wrst_n | is_ten(int'(wb));", "CAUTION"),
                # through a register that is not modelled, or up to four that are,
                ("logic last; wire stop = ~wrst_n | last; always @(posedge wclk or negedge wclk) last <= wb == 11;", "CAUTION"),
                ("logic last; wire stop = ~wrst_n | last; always @(posedge wclk) last <= wb == 11; "
                 "always @(negedge wrst_n) last <= 0;", "CAUTION"),
                (f"logic [3:0] last; wire stop = ~wrst_n | last[3]; {flop} last <= 0; else last <= {{last[2:0], wb == 11}};",
                 "CAUTION"),
                # or through the clock of one.
                ("logic last; wire late = wb == 11, stop = ~wrst_n | last; "
                 "always_ff @(posedge late or negedge wrst_n) if (!wrst_n) last <= 0; else last <= 1;", "CAUTION"),
                ("logic last = 0; wire late = wb == 11, stop = ~wrst_n | last; "
                 "always @(posedge late or negedge late) last <= ~last;", "CAUTION")):
            with self.subTest(signals=signals):
                rows = self.pointers((self.COUNT, "always_comb wn = wb + push;"), cells,
                                     (reset, f"{signals}\n  always_ff @(posedge wclk or posedge stop)\n    if (stop) begin wb"),
                                     args=("--ignore-unknown-modules",))
                self.assertEqual(rows[1][0], category)

    def test_pointer_without_an_asynchronous_reset(self):
        info = ("INFO", "Ac_cdc01")
        caution = ("CAUTION", "Ac_cdc04")
        old = "always_ff @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb <= 0; wg <= 0; end\n    else begin"
        clear = "if (%s) begin wb <= 0; wg <= 0; end else begin"
        for signals, reset, pointer in (
                ("", clear % "!wrst_n", info),
                ("initial begin wb = 0; wg = 0; end", "begin", info),
                ("initial begin wb = 6; wg = 5; end", "begin", info),
                # a reset synchronizer
                ("logic [1:0] up; always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) up <= 0; "
                 "else up <= {up[0], 1'b1};", clear % "!up[1]", info),
                # a sequence of resets, each of which waits for all before it
                ("logic [19:0] up; always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) up <= 0; "
                 "else for (int i = 0; i < 20; i++) up[i] <= &(up | ~20'h0 << i);", clear % "!up[19]", info),
                ("", "begin", caution),
                ("initial begin wb = 0; wg = 3; end", "begin", caution),
                ("initial wb = 0;", "begin", caution),
                # a clear that is no reset, or that comes again
                ("", clear % "clear", caution),
                ("initial begin wb = 0; wg = 0; end", clear % "clear", caution),
                ("logic again; always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) again <= 1; "
                 "else again <= ~again;", clear % "again", caution),
                # nothing says what this one holds at the start
                ("logic up; always_ff @(posedge wclk) up <= 1;", clear % "!up", caution),
                # an initial block that waits, or another clock, writes these, too
                ("logic up; initial #500 up = 0; always @(posedge wclk or negedge wrst_n) if (!wrst_n) up <= 0; "
                 "else up <= 1;", clear % "!up", caution),
                ("logic up; always @(posedge wclk or posedge rclk) up <= wrst_n;", clear % "!up", caution),
                # these never clear the pointer, whatever resets them
                ("logic [1:0] up; always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) up <= 3; "
                 "else up <= {up[0], 1'b1};", clear % "!up[1]", caution),
                ("logic up; always_ff @(posedge wclk) up <= wrst_n;", clear % "up", caution),
                # no reset decides about this one
                ("initial begin wb = 0; wg = 0; end logic up = 0; always_ff @(posedge wclk) up <= 1;", clear % "up", caution)):
            with self.subTest(signals=signals, reset=reset):
                edit = (old, f"{signals} always_ff @(posedge wclk) {reset}")
                if pointer == info:
                    self.assertEqual(self.fifo(edit), [info] * 3)
                else:
                    self.assertEqual(self.pointers(edit), [info, pointer])
        # The name of this reset does not say which level is active.
        was = "logic was, stop; always_ff @(posedge wclk) begin was <= wrst; stop <= %s; end"
        for stop, pointer in (("wrst", info), ("wrst | was", info), ("wrst & ~was", caution), ("~wrst & was", caution),
                              ("wrst ^ was", caution)):
            with self.subTest(stop=stop):
                rows = self.pointers((old, f"{was % stop} always_ff @(posedge wclk) {clear % 'stop'}"), reset="wrst")
                self.assertEqual(rows[1], pointer)

    def test_declared_reset_of_a_pointer(self):
        old = "always_ff @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb <= 0; wg <= 0; end"
        for port, clear, sgdc, pointer in (
                ("wipe", "wipe", "", "CAUTION"),
                ("wipe", "wipe", "reset -name wipe -value 1", "INFO"),
                # the declaration goes before the name
                ("srst", "srst", "", "INFO"),
                ("srst", "srst", "reset -name srst -value 0", "CAUTION"),
                # a field or a bit says nothing about the others, and goes before the whole
                ("struct packed {logic wipe, wipe_all;} w", "w.wipe", "reset -name w.wipe -value 1", "INFO"),
                ("struct packed {logic wipe, wipe_all;} w", "w.wipe_all", "reset -name w.wipe -value 1", "CAUTION"),
                ("[1:0] wipe", "wipe[1]", "reset -name wipe -value 1", "INFO"),
                ("[1:0] wipe", "wipe[1]", "reset -name wipe[1] -value 0\nreset -name wipe -value 1", "CAUTION"),
                ("[1:0] wipe", "wipe[0]", "reset -name wipe[1] -value 0\nreset -name wipe -value 1", "INFO")):
            with self.subTest(clear=clear, sgdc=sgdc):
                rows = self.pointers((old, f"always_ff @(posedge wclk) if ({clear}) begin wb <= 0; wg <= 0; end"),
                                     ("get, clear,", f"get, clear, input {port},"), sgdc=sgdc)
                self.assertEqual(rows[1][0], pointer)

    def test_pointer_without_a_binary_register(self):
        count = (self.COUNT, "always_comb for (int i = 0; i < 4; i++) wb[i] = ^(wg >> i); " + self.COUNT)
        reset = "always_ff @(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb <= 0; wg <= 0; end\n    else begin wb <= wn; wg <= wgn; end"
        for start, category in (("always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) wg <= 0; else", "INFO"),
                                ("initial wg = 5; always_ff @(posedge wclk)", "INFO"),
                                # nothing says where it starts
                                ("always_ff @(posedge wclk)", "CAUTION"),
                                # it clears itself
                                ("logic up; always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) up <= 0; "
                                 "else up <= wg != 14; always_ff @(posedge wclk or negedge up) if (!up) wg <= 0; else", "CAUTION")):
            with self.subTest(start=start):
                self.assertEqual(self.pointers(count, (reset, f"{start} wg <= wgn;"))[1][0], category)

    def test_storage_written_when_full(self):
        write = "always_ff @(posedge wclk) if (push) mem"
        for reset in ("rst_n", "wrst_n"): # the form of the RTL shows the code only with a reset that is known by its name
            for guard, category in (("if (put)", "CAUTION"), ("", "CAUTION"), ("if (~full)", "INFO"),
                                    ("if (put && !full)", "INFO")):
                with self.subTest(reset=reset, guard=guard):
                    storage, *pointers = self.fifo((write, f"always_ff @(posedge wclk) {guard} mem"), reset=reset)
                    self.assertEqual(storage, (category, "Ac_cdc13" if category == "CAUTION" else "Ac_cdc01"))
                    self.assertEqual(pointers, [("INFO", "Ac_cdc01")] * 2)
        # The form alone shows the code of a pointer that has no model.
        loop = ("wg <= wgn; end", "wg <= wgn; begin int n; n = 0; while (n < 3) n++; end end")
        row = self.fifo_rows(loop, (write, "always_ff @(posedge wclk) if (put) mem"), reset="rst_n")["top.mem"]
        self.assertEqual((row["category"], row["rule"]), ("INFO", "Ac_cdc01"))
        self.assertIn(self.NOTE, row["recommendation"])

    def test_what_decides_about_a_write_when_full(self):
        flop = "always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) "
        word, part = "mem[wb[2:0]] <= d;", "mem[wb[2:0]][2 * n +: 2] <= d[1:0];"
        swap = "mem[wb[2:0]] <= {mem[wb[2:0]][3:0], mem[wb[2:0]][7:4]};"
        # A register in front keeps the request while the FIFO is full.
        held = ("logic v;", "v & ~full", flop + "v <= 0; else if (!v || !full) v <= put;")
        # The request also comes back from the read side.
        back = ("logic l1, l2, lt; wire go = put | l2;", "go & ~full",
                flop + "{l2, l1} <= 0; else {l2, l1} <= {l1, lt}; "
                "always_ff @(posedge rclk or negedge rrst_n) if (!rrst_n) lt <= 0; else if (pop) lt <= ~lt;")
        # Four writes fill an entry.
        parts = ("logic [1:0] n;", "put & ~full & (&n)", flop + "n <= 0; else n <= n + (put & ~full);")
        steps = ("logic [1:0] n; logic busy;", "busy & (&n)",
                 flop + "{busy, n} <= 0; else if (busy) {busy, n} <= {~&n, n + 2'd1}; else busy <= put & ~full;")
        # Nothing is known about the reset of the pointer.
        reset = ("@(posedge wclk or negedge wrst_n)\n    if (!wrst_n) begin wb",
                 "@(posedge wclk or negedge rst)\n    if (!rst) begin wb")
        lock = "vendor_pll pll(.locked(rst));"
        # A ninth bit of each entry says whether the reader still needs it.
        used = ("logic [3:0] cb; wire free = cb != {r2[3], ^r2[3:2], ^r2[3:1], ^r2};", "put & ~full",
                flop + "cb <= 0; else cb <= cb + free;")
        ninth = (("logic [7:0] mem[8];", "logic [8:0] mem[8];"),
                 ("(wb ^ (wb >> 1)) == {~r2[3:2], r2[1:0]}", "mem[wb[2:0]][8]"))
        plain = ("", "put & ~full", "")
        lane = "for (int i = 0; i < 4; i++) if (put & (~full | i == %s)) mem[wb[2:0]][2 * i +: 2] <= d[2 * i +: 2];"
        # The last column says whether the storage is written when the FIFO is full, or None if that is not known.
        for (signals, push, logic), write, full, *edits in (
                (plain, "if (push) " + word, False),
                # one lane, or one entry
                (plain, lane % 1, True),
                (plain, lane % 3, True),
                (plain, "if (put & (~full | wb[2:0] == 5)) " + word, True),
                # a bit that is cleared, or an entry that is rotated, at other times than the ones before it
                (plain, f"begin if (push) {word} if (put && wb[2:0] == 7) mem[1][5] <= 0; end", None),
                (plain, f"begin if (push) {word} if (push && wb[2:0] == 7) mem[0] <= {{mem[0][0], mem[0][7:1]}}; "
                 "if (put && wb[2:0] == 7) mem[1] <= {mem[1][0], mem[1][7:1]}; end", None),
                (plain, f"begin if (push) {word} if (put && wb[2:0] == 7) mem[1] <= mem[0]; end", None),
                (plain, f"begin if (push) {word} mem[1][5] <= mem[1][5] ^ (put && wb[2:0] == 7); end", True),
                # what it holds changes it
                (plain, "if (put) mem[wb[2:0]] <= ~mem[wb[2:0]];", True),
                (plain, f"begin if (push) {word} if (put && wb[2:0] == 1) mem[1] <= full ? ~mem[1] : d; end", True),
                (plain, f"begin if (put) {swap} if (push) {word} end", True),
                (plain, f"begin if (put) mem[wb[2:0]] <= mem[wb[2:0] - 3'd1]; if (push) {word} end", True),
                (plain, f"begin if (push) {word} if (put) mem[wb[2:0]][7] <= ^mem[wb[2:0]][6:0]; end", True),
                (plain, "for (int k = 0; k < 8; k++) if (k == wb[2:0]) begin if (push) mem[k] <= d; "
                 "else if (put) mem[k][3] <= ~mem[k][3]; end", True),
                (plain, f"if (push) {swap}", False),
                (plain, "if (push) mem[wb[2:0]] <= mem[wb[2:0]] ^ d;", False),
                (plain, f"begin if (put) mem[wb[2:0]] <= mem[wb[2:0]]; if (push) {word} end", False),
                # a multiplier of the pointer is too much for the proof
                (("logic [31:0] y;", "put & ~full",
                  "always_comb begin y = 0; for (int i = 0; i < 16; i++) if (wb[i]) y += wb[31:16] << i; end"),
                 "if (put & ~(full | y[15])) " + word, None,
                 ("logic [3:0] wb,", "logic [31:0] wb,"), ("{~r2[3:2], r2[1:0]}", "{~r2[31:30], r2[29:0]}")),
                # a loop that is too long to follow writes it
                (plain, "for (int i = 0; i < 5000; i++) if (push && i == wb[2:0]) mem[i % 8] <= d;", None),
                # it reads the flag, but not in the way that the pointer does,
                (plain, "if (put | full) " + word, None),
                (plain, "if (put & full) " + word, None),
                (plain, "if (put & (~full | clear)) " + word, None),
                # or a signal of its own, which can say anything
                (("wire we;", "put & ~full", "buf(we, put);"), "if (we) " + word, None),
                (("wire we;", "put & ~full", "vendor_buf b(.a(put), .y(we));"), "if (we) " + word, None),
                (("logic was;", "put & ~full", flop + "was <= 0; else was <= full;"), "if (put & ~was) " + word, None),
                # it compares the binary values instead of the codes
                (("wire [3:0] far = {r2[3], ^r2[3:2], ^r2[3:1], ^r2}; wire last = wb == {~far[3], far[2:0]};",
                  "put & ~full", ""), "if (put & ~last) " + word, False),
                # it follows the write pointer alone
                (("logic odd;", "put & ~full", "always_ff @(posedge wclk) odd <= wb[3];"), "if (put | odd) " + word, True),
                (held, "if (v) " + word, True),
                (held, "if (push) " + word, False),
                (back, "if (go) " + word, True),
                (back, "if (push) " + word, False),
                # another synchronizer brings in the read pointer, too
                (("logic [3:0] s1, s2;", "put & ~full", flop + "{s2, s1} <= 0; else {s2, s1} <= {s1, rg};"),
                 "if (put) " + word, True),
                (parts, "if (put) " + part, True),
                (parts, "if (put & ~full) " + part, None),
                (steps, "if (busy) " + part, None),
                (used, "begin if (free) mem[cb[2:0]][8] <= 0; if (push) mem[wb[2:0]] <= {1'b1, d}; end", None, *ninth),
                (used, "begin if (free) mem[cb[2:0]][8] <= 0; if (put) mem[wb[2:0]] <= {1'b1, d}; end", True, *ninth),
                (used, "if (push) mem[wb[2:0]] <= {1'b1, d}; else if (put) mem[wb[2:0]] <= {1'b1, mem[wb[2:0]][3:0], "
                 "mem[wb[2:0]][7:4]}; else if (free) mem[cb[2:0]][8] <= 0;", True, *ninth),
                # that bit holds the write back while the pointer compares the codes
                (used, "begin if (free) mem[cb[2:0]][8] <= 0; if (put & ~mem[wb[2:0]][8]) mem[wb[2:0]] <= {1'b1, d}; end",
                 None, ninth[0]),
                (used, "begin if (free) mem[cb[2:0]][8] <= 0; if (push) mem[wb[2:0]] <= {1'b1, d}; "
                 f"else if (put & ~mem[wb[2:0]][8]) {swap} end", None, ninth[0]),
                # the parent does not put when it is full
                (("wire rst;", "put", lock), "if (put) " + word, False, reset),
                (("wire rst;", "put & ~full", lock), "if (put) " + word, True, reset),
                (("wire is_full;", "put & ~is_full", "vendor_compare cmp(.a(wb), .b(r2), .full(is_full));"),
                 "if (put) " + word, True),
                # only the second reason to wait has a model
                (("wire is_full, stall = r2 == 5;", "put & ~is_full & ~stall", "buf(is_full, full);"),
                 "if (put & ~stall) " + word, None),
                (("wire is_full, stall = r2 == 5;", "put & ~is_full & ~stall", "buf(is_full, full);"),
                 "if (push | put & stall & is_full) " + word, None),
                (("wire is_full, stall = r2 == 5;", "put & ~is_full & ~stall", "buf(is_full, full);"),
                 "if (push) " + word, False)):
            with self.subTest(signals=signals, push=push, write=write):
                row = self.fifo_rows(
                    (self.COUNT, "always_comb wn = wb + push;"),
                    ("  wire full", f"  {signals}\n  wire full"), ("push = put & ~full;", f"push = {push};"),
                    ("  always_ff @(posedge wclk) if (push) mem[wb[2:0]] <= d;\n", ""),
                    ("  always_ff @(posedge rclk) if (pop) q",
                     f"  {logic}\n  always_ff @(posedge wclk) {write}\n  always_ff @(posedge rclk) if (pop) q"),
                    *edits, args=("--ignore-unknown-modules",))["top.mem"]
                self.assertEqual((row["category"], row["rule"]),
                                 ("CAUTION", "Ac_cdc13") if full else ("INFO", "Ac_cdc01"))
                self.assertEqual(self.NOTE in row["recommendation"], full is None)

    def test_storage_of_any_shape(self):
        write = "always_ff @(posedge wclk) if (push) mem[wb[2:0]] <= d;"
        shapes = (("logic [7:0] mem[8];", "mem[wb[2:0]]", "%s"),
                  ("logic [7:0] mem[7:0];", "mem[wb[2:0]]", "%s"),
                  ("logic [7:0] mem[8];", "mem[wb[2:0]]", "if (1) begin : g %s end"),
                  ("logic [7:0] mem[4][2];", "mem[wb[2:1]][wb[0]]", "if (1) begin : g %s end"),
                  ("logic [7:0][7:0] mem;", "mem[wb[2:0]]", "%s"),
                  ("struct { logic v; logic [7:0] m[8]; logic w; } mem;", "mem.m[wb[2:0]]", "%s"))
        for declared, entry, block in shapes:
            for fault in ("", "[4]", "[7]", "2", "5"):
                if fault.isdigit(): # one bit of one entry
                    extra = f"if (put && wb[2:0] == {fault}) {entry}[6] <= d[6];"
                else:
                    extra = f"if (put) {entry}{fault} <= d{fault};" if fault else ""
                with self.subTest(declared=declared, block=block, fault=fault):
                    rows = self.fifo_rows(
                        ("logic [7:0] mem[8];", declared),
                        (write, block % f"always_ff @(posedge wclk) begin if (push) {entry} <= d; {extra} end"),
                        ("q <= mem[rb[2:0]]", "q <= " + entry.replace("wb", "rb")))
                    (row,) = [r for name, r in rows.items() if name not in ("top.rg", "top.wg")]
                    self.assertEqual((row["category"], row["rule"]),
                                     ("CAUTION", "Ac_cdc13") if fault else ("INFO", "Ac_cdc01"))
                    self.assertNotIn(self.NOTE, row["recommendation"])

    def test_other_arrays_beside_the_storage(self):
        """The storage is the only memory. An array that synchronizes a pointer is none."""
        top, info, bad = "module top(", ("INFO", "Ac_cdc01"), ("VIOLATION", "Ac_cdc01")
        stages = """
module stages #(parameter W = 4, N = 2)(input logic clk, rst_n, input logic [W-1:0] d, output logic [W-1:0] q);
  logic [W-1:0] p[N];
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) for (int i = 0; i < N; i++) p[i] <= 0;
    else begin p[0] <= d; for (int i = 1; i < N; i++) p[i] <= p[i-1]; end
  assign q = p[N-1];
endmodule
module top("""
        to_write = ("always_ff @(posedge wclk or negedge wrst_n) if (!wrst_n) {r2, r1} <= 0; else {r2, r1} <= {r1, rg};",
                    "stages u_r(wclk, wrst_n, rg, r2);")
        to_read = ("always_ff @(posedge rclk or negedge rrst_n) if (!rrst_n) {w2, w1} <= 0; else {w2, w1} <= {w1, wg};",
                   "stages #(.N(3)) u_w(rclk, rrst_n, wg, w2);")
        here = ("logic [3:0] rs[2]; assign r2 = rs[1]; always_ff @(posedge wclk or negedge wrst_n) "
                "if (!wrst_n) begin rs[0] <= 0; rs[1] <= 0; end else begin rs[0] <= rg; rs[1] <= rs[0]; end ")
        flat = ("logic [7:0] rs; assign r2 = rs[7:4]; always_ff @(posedge wclk or negedge wrst_n) "
                "if (!wrst_n) rs <= 0; else rs <= {rs[3:0], rg}; ")
        loop = flat.replace("rs <= {rs[3:0], rg};", "for (int i = 0; i < 8; i++) rs[i] <= i < 4 ? rg[i] : rs[i-4];")
        pop = "assign rn = rb + pop;"
        write = "always_ff @(posedge wclk) if (push) mem[wb[2:0]] <= d;"
        for edits, storage in ((((top, stages), to_write), info),
                               (((top, stages), to_read), info),
                               (((top, stages), to_write, to_read), info),
                               (((to_write[0], ""), (pop, here + pop)), info),
                               (((to_write[0], ""), (pop, flat + pop)), info),
                               (((to_write[0], ""), (pop, loop + pop)), info),
                               # one of two memories
                               (((write, write + " logic [7:0] m2[8]; " + write.replace("mem", "m2")),), bad)):
            with self.subTest(edits=edits):
                self.assertEqual(self.fifo(*edits), [storage, info, info])
        self.assertEqual(self.fifo((top, stages), to_write, ("if (push) mem", "if (put) mem"))[0], ("CAUTION", "Ac_cdc13"))

    def test_storage_written_in_parts(self):
        for entry, lanes in (("mem[wb[2:0]]", 64), ("mem.m[wb[2:0]]", 64), ("mem[wb[2:0]]", 512)):
            part = "i" if lanes == 512 else "8 * i +: 8"
            for fault in ("", f"if (put && wb[2:0] == 3) {entry}[300] <= d[300];", f"if (put) {entry}[511] <= d[511];"):
                with self.subTest(entry=entry, lanes=lanes, fault=fault):
                    rows = self.fifo_rows(
                        ("logic [7:0] mem[8];", "struct { logic v; logic [511:0] m[8]; } mem;" if "." in entry
                         else "logic [511:0] mem[8];"),
                        ("input logic [7:0] d, output logic [7:0] q", "input logic [511:0] d, be, output logic [511:0] q"),
                        ("if (push) mem[wb[2:0]] <= d;",
                         f"begin if (push) for (int i = 0; i < {lanes}; i++) if (be[i]) {entry}[{part}] <= d[{part}]; {fault} end"),
                        ("q <= mem[rb[2:0]]", "q <= " + entry.replace("wb", "rb")))
                    (row,) = [r for name, r in rows.items() if name not in ("top.rg", "top.wg")]
                    self.assertEqual((row["category"], row["rule"]),
                                     ("CAUTION", "Ac_cdc13") if fault else ("INFO", "Ac_cdc01"))
                    self.assertNotIn(self.NOTE, row["recommendation"])

    def test_deep_storage(self):
        for old, new in (("[3:0]", "[10:0]"), ("[2:0]", "[9:0]"), ("[3:2]", "[10:9]"), ("[1:0]", "[8:0]"),
                         ("mem[8]", "mem[1024]")):
            self.FIFO = self.FIFO.replace(old, new)
        for fault, rule in (("", "Ac_cdc01"), (" || put && wb[9:0] == 1000", "Ac_cdc13")):
            with self.subTest(fault=fault):
                row = self.fifo_rows(("if (push)", f"if (push{fault})"))["top.mem"]
                self.assertEqual(row["rule"], rule)
                self.assertNotIn(self.NOTE, row["recommendation"])

    def test_storage_beyond_the_model(self):
        comb = (self.COUNT, "always_comb wn = wb + push;")
        write = ("always_ff @(posedge wclk) if (push) mem[wb[2:0]]", "always_ff @(posedge wclk) if (put) mem[{d, wb[2:0]}]")
        for size, category in ((8, "CAUTION"), (16384, "INFO")):
            row = self.fifo_rows(comb, write, ("mem[8]", f"mem[{size}]"))["top.mem"]
            self.assertEqual(row["category"], category)
            self.assertEqual(self.NOTE in row["recommendation"], category == "INFO")
        # The largest one, packed, with a request that is far from the address in the order of the variables.
        row = self.fifo_rows(comb, ("logic [7:0] mem[8]", "logic [255:0][31:0] mem"),
                             ("put, get, clear, input logic [7:0] d, output logic [7:0] q",
                              "get, clear, input logic [15:0] put, input logic [31:0] d, output logic [31:0] q"),
                             ("push = put &", "push = put[12] &"),
                             ("if (push) mem[wb[2:0]]", "if (put[12]) mem[{d[4:0], wb[2:0]}]"))["top.mem"]
        self.assertEqual(row["rule"], "Ac_cdc13")
        # The form of the RTL shows that this one is written only when the pointer goes on.
        row = self.fifo_rows((self.COUNT, "assign wn = wb + 4'd1;"), ("else begin wb <= wn;", "else if (push) begin wb <= wn;"),
                             ("mem[8]", "mem[16384]"), reset="rst_n")["top.mem"]
        self.assertEqual(row["category"], "INFO")
        self.assertNotIn(self.NOTE, row["recommendation"])

    def test_verdict_of_a_fifo_does_not_depend_on_the_ones_before(self):
        fifo = self.FIFO.replace("module top(", "module fifo #(parameter bit GUARD = 1)(")
        for old, new in ((self.COUNT, "always_comb wn = wb + push;"), ("mem[8]", "mem[1024]"),
                         ("if (push) mem", "if (GUARD ? push : put) mem")):
            self.assertEqual(fifo.count(old), 1, old)
            fifo = fifo.replace(old, new)
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "many.sv").write_text(fifo + """
module top(input logic wclk, rclk, wrst_n, rrst_n, put, get, clear, input logic [7:0] d, output logic [7:0] q[200]);
  for (genvar i = 0; i < 200; i++) begin : g
    fifo #(.GUARD(i % 199 != 0)) u(.wclk, .rclk, .wrst_n, .rrst_n, .put, .get, .clear, .d, .q(q[i]));
  end
endmodule
""")
            run = subprocess.run([BINARY, "cdc", "--top", "top", "many.sv", "--format", "json", "-o", "out", "-q"],
                                 cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(run.returncode, 255, run.stderr)
            rows = json.loads(Path(tmp, "out/cdc_report.json").read_text())["crossings"]
        self.assertEqual(len(rows), 600)
        self.assertEqual({(r["source"], r["rule"]) for r in rows if r["category"] != "INFO"},
                         {("top.g[0].u.mem", "Ac_cdc13"), ("top.g[199].u.mem", "Ac_cdc13")})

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
