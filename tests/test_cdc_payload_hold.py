"""Check that the source holds a payload captured under a synchronized request."""
import csv
import json
import re
import subprocess
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
HOLD = Path(__file__).resolve().parent / "cdc/hold"
sys.path.insert(0, str(HOLD.parents[2]))
from bench.data_hold.capture_roles.check_roles import cases as role_cases
from bench.data_hold.divider_replay import circuits
from bench.data_hold.opposite_edges import designs as opposite_edges

RTL = [HOLD / "payload_hold.sv", HOLD / "hold_search.sv", HOLD / "hold_rules.sv"]
STARTUP = HOLD.parents[2] / "bench/opentitan/hold_usb_startup"


def tops(kind):
    return re.findall(rf"^module ({kind}_\w+)", "".join(f.read_text() for f in RTL), re.MULTILINE)


class PayloadHold(unittest.TestCase):
    def run_report(self, top, *args, rtl=RTL, **files):
        with tempfile.TemporaryDirectory() as tmp:
            for name, text in files.items():
                Path(tmp, name).write_text(text)
                args = (*args, f"--{name}", name)
            proc = subprocess.run([BINARY, "cdc", "--top", top, *rtl, "--format", "json", "-o", "out", "-q", *args],
                                  cwd=tmp, text=True, capture_output=True, check=False)
            self.assertIn(proc.returncode, range(255), proc.stderr)
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
        self.check_hold_summary(report)
        return proc.returncode, report

    def check_hold_summary(self, report):
        statuses = Counter()
        proofs = Counter()
        direct = 0
        for row in report["crossings"]:
            if "hold_check" not in row:
                direct += bool(row.get("direct_capture"))
                continue
            hold = row["hold_check"]
            statuses[hold["status"]] += 1
            if hold["status"] != "proven":
                self.assertNotIn("proof_kind", hold)
                self.assertNotIn("proof_label", hold)
                continue
            # Use the existing proof evidence as an independent cross-check.
            flags = [name for name in ("path_exclusion", "mode_masked", "receiver_invariant",
                     "reset_masked", "reset_held", "reset_invariant", "completion_invariant",
                     "settled_invariant", "source_invariant") if hold.get(name)]
            if hold.get("invariant_bits"):
                flags.append("lane_invariant")
            if "edge before a capture and the capture." in hold["reason"]:
                flags.append("capture_interval")
            self.assertEqual(len(flags), 1, hold)
            self.assertEqual(hold.get("proof_kind"), flags[0], hold)
            self.assertTrue(hold.get("proof_label"))
            proofs[flags[0]] += 1
        if not (statuses or direct):
            self.assertNotIn("data_hold_summary", report)
            return
        counts = {key: statuses[key] for key in ("proven", "unproven", "conditional", "violated")}
        self.assertEqual(report.get("data_hold_summary"), {
            "checked": sum(statuses.values()), **counts, "proof_kinds": dict(proofs),
            "direct_without_check": direct,
        })

    def crossings(self, top, *args, **kwargs):
        code, report = self.run_report(top, *args, **kwargs)
        return code, report["crossings"]

    def test_quasi_static_needs_every_auxiliary_bit(self):
        rtl = """
module top(input logic clk_a, clk_b, rst_n, trig, d, input logic [1:0] wdata, output logic data_b);
    logic [1:0] mask;
    logic req, ack, a1, a2, b1, b2, payload_a;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 0; payload_a <= 0; a1 <= 0; a2 <= 0; end
        else begin
            a1 <= ack; a2 <= a1;
            if (trig && (&mask) && req == a2) begin req <= ~req; payload_a <= d; end
        end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin mask <= 0; ack <= 0; data_b <= 0; b1 <= 0; b2 <= 0; end
        else begin
            mask <= wdata; b1 <= req; b2 <= b1; ack <= b2;
            if (b2 != ack) data_b <= payload_a;
        end
endmodule
"""
        clocks = ("clock -name clk_a -domain A\nclock -name clk_b -domain B\n"
                  "reset -name rst_n -value 0 -async\n")
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp, "mask.sv")
            for direction in ("[1:0]", "[0:1]"):
                source.write_text(rtl.replace("[1:0]", direction))
                for pattern in ("mask[0]", "mask[1]", "mask[1:0]", "mask[0] mask[1]", "mask[1] mask[0]"):
                    with self.subTest(direction=direction, pattern=pattern):
                        sgdc = clocks + f"quasi_static -name {pattern}\n"
                        _, report = self.run_report("top", rtl=[source], sgdc=sgdc)
                        hold, = (r["hold_check"] for r in report["crossings"]
                                 if r["source"] == "top.payload_a" and r["dest"] == "top.data_b")
                        unused = [d["signal"] for d in report["unused_declarations"]]
                        if pattern in ("mask[0]", "mask[1]"):
                            self.assertEqual(hold["status"], "unproven")
                            self.assertEqual(unused, ["top." + pattern])
                        else:
                            self.assertEqual(hold["status"], "proven")
                            self.assertEqual(unused, [])
                            for lane in (0, 1):
                                self.assertIn(f"SGDC quasi_static mask[{lane}]", " ".join(hold["assumptions"]))

    def periodic_staged(self, period, *args, extra="", early=1):
        top = "staged"
        clocks = ("current_design staged\nclock -name clk_a -period 10 -domain A\n"
                  f"clock -name clk_b -period {period} -domain B\n")
        _, (row,) = self.payload(top, "-G", f"Early={early}", "--data-hold-periodic", *args,
                                sgdc=clocks + extra, rtl=[HOLD.parents[2] / "bench/data_hold/staged.sv"])
        return row["hold_check"]

    def test_periodic_reports_preserve_the_ratio(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "clocks.sgdc").write_text("current_design run_bit\nclock -name clk_a -period 1.234567 -domain A\n"
                                                "clock -name clk_b -period 2.469134 -domain B\n")
            subprocess.run([BINARY, "cdc", "--top", "run_bit", *RTL, "--format", "all", "--emit-sva", "a.sva",
                            "-o", "out", "-q", "--sgdc", "clocks.sgdc", "--data-hold-periodic"],
                           cwd=tmp, check=True, capture_output=True)
            for name in ("out/cdc_report.md", "a.sva"):
                self.assertIn("1.234567 ns / 2.469134 ns", Path(tmp, name).read_text())

    def test_periodic_reports_preserve_both_verdicts(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "clocks.sgdc").write_text("current_design run_bit\nclock -name clk_a -period 10 -domain A\n"
                                                "clock -name clk_b -period 13 -domain B\n")
            subprocess.run([BINARY, "cdc", "--top", "run_bit", *RTL, "--format", "all", "--emit-sva", "a.sva",
                            "-o", "out", "-q", "--sgdc", "clocks.sgdc", "--data-hold-periodic"],
                           cwd=tmp, check=True, capture_output=True)
            for name in ("out/cdc_report.md", "a.sva"):
                text = Path(tmp, name).read_text()
                self.assertIn("Periodic data-hold", text)
                self.assertIn("10 ns", text)
                self.assertIn("13 ns", text)
                self.assertIn("no coincident active edges", text)
            self.assertIn("hold?.periodic", Path(tmp, "out/cdc_report.html").read_text())
            self.assertIn("data-hold not verified", Path(tmp, "out/cdc_constraints.sdc").read_text())

    def test_periodic_reports_its_own_limits(self):
        for kind, n in [("depth", 5), ("bdd_nodes", 1024)]:
            flag = "--data-hold-" + kind.replace("_", "-")
            with self.subTest(kind=kind):
                hold = self.periodic_staged(13, flag, str(n))
                self.assertEqual(hold["status"], "violated")
                self.assertNotIn("resource_limit", hold)
                p = hold["periodic"]
                self.assertEqual(p["status"], "unproven")
                stop = p["resource_limit"]
                self.assertEqual((stop["kind"], stop["limit"]), (kind, n))
                self.assertIn(flag, p["limit_advice"])
                self.assertNotIn("limit_advice", hold)

    def test_periodic_carries_case_assumptions(self):
        hold = self.periodic_staged(2, extra="set_case_analysis -name ready -value 1\n")
        self.assertEqual(hold["periodic"]["status"], "proven")
        self.assertIn("SGDC set_case_analysis fixes staged.ready to 1.", hold["periodic"]["assumptions"])

    def test_periodic_pdr_sweep(self):
        with (HOLD.parents[2] / "bench/data_hold/sweep.csv").open() as f:
            labels = list(csv.DictReader(f))
        self.assertEqual(len(labels), 26)
        for row in labels:
            period = int(row["period_b_ps"]) / 1000
            extra = "set_case_analysis -name ready -value 1\n" if row["ready"] == "high" else ""
            with self.subTest(period=period, ready=row["ready"]):
                result = self.periodic_staged(period, extra=extra)["periodic"]
                self.assertEqual(result["cycle_edges"], int(row["rotations"]))
                self.assertEqual(result["status"], row["data_hold"])

    def test_periodic_phase_search(self):
        for period, expected in [(13, "proven"), (4, "violated"), (2, "violated")]:
            with self.subTest(period=period):
                p = self.periodic_staged(period)["periodic"]
                self.assertEqual(p["status"], expected)
                if expected == "violated":
                    self.assertEqual(len(p["edges"]), len(p["trace"]))
                    self.assertTrue(p["edges"].endswith("SD"))
                    if period == 2:
                        self.assertIn("SDDDDDSD", p["edges"])
                else:
                    self.assertNotIn("trace", p)

    def test_periodic_isolates_pairs(self):
        with tempfile.TemporaryDirectory() as tmp:
            top = Path(tmp, "pair.sv")
            top.write_text("""
module pair(input logic a, b, c, rst_n, send, d, ready, output logic x, y);
    staged #(.Early(1)) u(.clk_a(a), .clk_b(b), .ready(c), .rst_n, .send, .d, .data_b(x));
    staged #(.Early(1)) v(.clk_a(a), .clk_b(b), .ready, .rst_n, .send, .d, .data_b(y));
endmodule
""")
            rtl = [top, HOLD.parents[2] / "bench/data_hold/staged.sv"]
            sgdc = ("current_design pair\nclock -name a -period 10 -domain A\nclock -name b -period 2 -domain B\n"
                    "clock -name c -period 2 -domain C\n")
            expected = self.crossings("pair", rtl=rtl, sgdc=sgdc)
            code, rows = self.crossings("pair", "--data-hold-periodic", rtl=rtl, sgdc=sgdc)
            checks = {row["source"]: row["hold_check"].pop("periodic") for row in rows
                      if "periodic" in row.get("hold_check", {})}
            self.assertEqual((code, rows), expected)
            self.assertEqual(checks["pair.u.data_a"]["status"], "unproven")
            self.assertEqual(checks["pair.v.data_a"]["edges"], "SDDDDDSD")

    def test_periodic_rejects_clock_as_enable(self):
        # C and B run at the same period. Sampling C at B edges cannot
        # produce the 0,0,0,1 pattern of a freely chosen ready signal.
        for name in ("ready", "clk_c"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "staged.sv")
                rtl.write_text((HOLD.parents[2] / "bench/data_hold/staged.sv").read_text().replace("ready", name))
                clocks = ("current_design staged\nclock -name clk_a -period 10 -domain A\n"
                          "clock -name clk_b -period 2 -domain B\n"
                          f"clock -name {name} -period 2 -domain C\n")
                _, (row,) = self.payload("staged", "-G", "Early=1", "--data-hold-periodic", sgdc=clocks, rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "violated")
                self.assertEqual(hold["periodic"]["status"], "unproven")
                self.assertIn("clock", hold["periodic"]["reason"])
                self.assertNotIn("trace", hold["periodic"])

    def test_periodic_flags_unsynchronized_control(self):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "staged.sv")
            original = (HOLD.parents[2] / "bench/data_hold/staged.sv").read_text()
            rtl.write_text(original.replace("take = ready", "take = req"))
            _, (row,) = self.payload("staged", "-G", "Early=1", "--data-hold-periodic", rtl=[rtl],
                                    sdc=(HOLD.parents[2] / "bench/data_hold/staged.sdc").read_text())
            result = row["hold_check"]["periodic"]
            self.assertEqual(result["status"], "proven")
            self.assertIn("req", result["reason"])
            self.assertRegex(result["reason"], "no synchronizer|control synchronization")

    def test_periodic_long_clock_cycle(self):
        # Two declared periods from the pwrmgr comparison, on a small RTL fixture.
        sdc = (HOLD.parents[2] / "bench/data_hold/staged.sdc").read_text()
        sdc = sdc.replace("-period 10 ", "-period 39.5 ").replace("-period 13 ", "-period 4750 ")
        _, (row,) = self.payload("staged", "-G", "Early=1", "--data-hold-periodic", sdc=sdc,
                                rtl=[HOLD.parents[2] / "bench/data_hold/staged.sv"])
        p = row["hold_check"]["periodic"]
        self.assertEqual(p["status"], "proven")
        self.assertEqual(p["cycle_edges"], 9579)
        self.assertIs(p["original_order_possible"], False)
        fast = self.periodic_staged(0.05)["periodic"]
        self.assertEqual(fast["edges"], "S" + "D" * 200 + "SD")
        self.assertEqual(self.periodic_staged(0.05, "--data-hold-depth", "128")["periodic"]["status"], "unproven")

    def test_periodic_gates_require_fixed_open_enables(self):
        bench = HOLD.parents[2] / "bench/data_hold"
        rtl = [bench / "staged.sv", bench / "gated.sv"]
        for fixed, period, verdict in (("ab", 2, "violated"), ("ab", 13, "proven"),
                                       ("a", 2, "unsupported"), ("b", 2, "unsupported")):
            with self.subTest(fixed=fixed, period=period):
                constraints = ("clock -name clk_a -period 10 -domain A\n"
                               f"clock -name clk_b -period {period} -domain B\n")
                constraints += "".join(f"set_case_analysis -name en_{side} -value 1\n" for side in fixed)
                _, (row,) = self.payload("gated", "--data-hold-periodic", rtl=rtl, sgdc=constraints)
                check = row["hold_check"]["periodic"]
                self.assertEqual(check["status"], verdict)
                if verdict != "unsupported":
                    self.assertEqual((check["source_period_ns"], check["dest_period_ns"]), (10, period))
                    self.assertTrue(any("en_a" in term for term in check["assumptions"]))
                    self.assertTrue(any("en_b" in term for term in check["assumptions"]))

    def test_periodic_registered_gate_uses_the_actual_enable(self):
        bench = HOLD.parents[2] / "bench/data_hold"
        constraints = ("clock -name clk_a -period 10 -domain A\n"
                       "clock -name clk_b -period 13 -domain B\n"
                       "set_case_analysis -name en_a -value 1\n")
        _, (row,) = self.payload("registered_gate", "--data-hold-periodic",
                                 rtl=[bench / "registered_gate.sv"], sgdc=constraints)
        p = row["hold_check"]["periodic"]
        self.assertEqual(p["status"], "violated")
        # The first destination edge sees ce_b=0. Only even edges reach the FFs.
        self.assertGreaterEqual(p["edges"].count("D"), 6)
        self.assertEqual(p["edges"].count("D") % 2, 0)
        self.assertFalse(any("fixed gate" in term for term in p["assumptions"]))

    def test_periodic_gate_rejects_overridden_or_foreign_enable_ff(self):
        original = (HOLD.parents[2] / "bench/data_hold/registered_gate.sv").read_text()
        clocks = ("clock -name clk_a -period 10 -domain A\n"
                  "clock -name clk_b -period 13 -domain B\n"
                  "set_case_analysis -name en_a -value 1\n")
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "gate.sv")
            for source, extra in [(original, "set_case_analysis -name ce_b -value 1\n"),
                                  (original.replace("posedge clk_b", "posedge clk_a"), "")]:
                with self.subTest(extra=extra):
                    rtl.write_text(source)
                    _, (row,) = self.payload("registered_gate", "--data-hold-periodic", rtl=[rtl],
                                             sgdc=clocks + extra)
                    self.assertEqual(row["hold_check"]["periodic"]["status"], "unsupported")

    def test_periodic_sdc_ratios(self):
        for period, expected in [(13, "proven"), (2, "violated"), (12.345678, "unsupported"),
                                 (1.0000001, "unsupported")]:
            with self.subTest(period=period):
                sdc = (HOLD.parents[2] / "bench/data_hold/staged.sdc").read_text()
                sdc = sdc.replace("-period 13 ", f"-period {period} ")
                code, (row,) = self.payload("staged", "-G", "Early=1", "--data-hold-periodic", sdc=sdc,
                                            rtl=[HOLD.parents[2] / "bench/data_hold/staged.sv"])
                self.assertEqual(code, 1)
                p = row["hold_check"]["periodic"]
                self.assertEqual(p["status"], expected)
                self.assertEqual("original_order_possible" in p, expected != "unsupported")

    def test_periodic_original_edge_order(self):
        for period, possible in [(13, False), (4, True), (2, False)]:
            with self.subTest(period=period):
                hold = self.periodic_staged(period)
                self.assertEqual(hold["status"], "violated")
                p = hold["periodic"]
                self.assertEqual(p["original_edges"], "SDDSD")
                self.assertIs(p["original_order_possible"], possible)
                self.assertEqual((p["source_period_ns"], p["dest_period_ns"]), (10, period))
        self.assertNotIn("periodic", self.periodic_staged(13, early=0))

    def test_periodic_does_not_override_free_clocks(self):
        code, (base,) = self.payload("run_bit")
        actual, (row,) = self.payload("run_bit", "--data-hold-periodic")
        self.assertEqual(code, actual)
        result = row["hold_check"].pop("periodic")
        self.assertEqual(row, base)
        self.assertEqual(result["status"], "unsupported")
        self.assertIn("period", result["reason"])

    def payload(self, top, *args, **kwargs):
        """The exit code and the rows from the payload of a design to its receiver."""
        code, crossings = self.crossings(top, *args, **kwargs)
        rows = [c for c in crossings if re.search(r"\.data_b(\[0\])?$", c["dest"]) and
                re.search(r"\.(data_a|data_h|held_a)[^.]*$", c["source"]) and c["rule"] != "Ac_cdc12"]
        self.assertTrue(rows)
        for row in rows:
            # A row is clean only with a proof. A finding keeps the rule that the structure gave it,
            # also if the proof has a reservation, which follows the first sentence.
            kind, hold = (row["category"], row["rule"], row["sync_type"]), row["hold_check"]
            clean, unclaimed = ("INFO", "Ac_cdc01", "mux_sync"), ("VIOLATION", "Ac_cdc01", "none")
            if "[Ac_cdc11]" in row["recommendation"]:
                self.assertNotEqual(row["category"], "INFO")
            elif hold["status"] != "proven":
                self.assertIn(kind, (("CAUTION", "Ac_cdc15", "mux_sync"), ("VIOLATION", "Ac_cdc15", "mux_sync"),
                                     ("CAUTION", "Ac_cdc04", "two_ff"), unclaimed))
            elif hold["reason"].endswith("edge before a capture and the capture."):
                self.assertEqual(kind, clean)
            elif hold["reason"].startswith("No bit of "):
                self.assertEqual(kind, ("INFO", "Ac_cdc01", "none"))
            else:
                self.assertIn(kind, (clean, unclaimed))
            self.assertEqual(bool(hold["trace"]), hold["status"] in ("violated", "conditional"))
            self.assertEqual("initial_state_reachability" in hold, hold["status"] == "conditional")
        return code, rows

    def test_initial_state_reachability(self):
        text = (HOLD / "initial_state.sv").read_text()
        for sensitivity, reset_data in (("", True), (" or negedge rst_n", True), (" or negedge rst_n", False)):
            with self.subTest(reset=sensitivity, reset_data=reset_data), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "startup.sv")
                variant = text.replace("posedge clk_b", "posedge clk_b" + sensitivity)
                rtl.write_text(variant if reset_data else variant.replace("data_b <= 0;", ""))
                code, (row,) = self.payload("startup", "--strict", rtl=[rtl])
                self.assertGreater(code, 0)
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "conditional")
                boot = hold["initial_state_reachability"]
                self.assertEqual(boot["reset_inputs"], ["rst_n=0"])
                self.assertIn("pending=1", boot["power_up"])
                self.assertIn("req_a=1", boot["release_state"])
                self.assertIn("r2=0", boot["release_state"])
                self.assertEqual(set(boot["reset_edges"]), {"clk_a", "clk_b"})
                edges = [line.split()[0] for line in hold["trace"]]
                self.assertGreaterEqual(edges.count("clk_b"), 2)
                self.assertEqual(edges[-2:], ["clk_a", "clk_b"])
                self.assertIn("send=1", hold["trace"][-2])
                self.assertIn("data_b 0->1 (capture)", hold["trace"][-1])

    def test_counter_startup(self):
        _, (row,) = self.payload("startup_count", "--strict", rtl=[HOLD / "startup_word.sv"])
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "conditional", hold)
        self.assertNotIn("step_limit", hold)
        self.assertIn("data_b[0] 0->1 (capture)", hold["trace"][-1])

    def test_startup_preserves_independent_samples(self):
        _, (row,) = self.payload("startup_samples", "--strict", rtl=[HOLD / "startup_word.sv"])
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "violated", hold)
        self.assertIn("samples pin", hold["trace"][0])
        self.assertIn("data_a[1]", hold["trace"][-1])

    def test_startup_preserves_per_lane_reset(self):
        _, (row,) = self.payload("startup_local_reset", "--strict", rtl=[HOLD / "startup_word.sv"])
        self.assertEqual(row["hold_check"]["status"], "unproven")
        self.assertIn("which the reset does not define", row["hold_check"]["reason"])

        _, (row,) = self.payload("startup_reset_input", "--strict", rtl=[HOLD / "startup_word.sv"])
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "violated", hold)
        self.assertIn("data_a[1]", hold["trace"][-1])

    def test_startup_does_not_hide_later_violation(self):
        # The low bit has a startup witness. The upper bits can change
        # during an ordinary transfer even when all registers start at zero.
        text = (HOLD / "initial_state.sv").read_text()
        text = text.replace("output logic q", "output logic [2:0] q")
        text = text.replace("logic data_a, data_b;", "logic [2:0] data_a, data_b;")
        text = text.replace("data_a <= d;", "data_a[0] <= d;")
        text = text.replace("req_a <= pending;", "req_a <= pending; if (send) data_a[2:1] <= {2{d}};")
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "mixed.sv")
            rtl.write_text(text)
            _, (row,) = self.payload("startup", "--strict", rtl=[rtl])
            hold = row["hold_check"]
            self.assertEqual(hold["status"], "violated", hold)
            self.assertIn("data_a[1]", hold["trace"][-1])

    def test_initial_state_constraints(self):
        # Freeze the feedback path. A free pending request is the only cause left.
        text = (HOLD / "initial_state.sv").read_text().replace(
            "req_a, ack_b, a1, a2, busy, seen, r1, r2;",
            "req_a=0, ack_b=0, a1=0, a2=0, busy=0, seen=0, r1=0, r2=0;")
        for declaration, expected in (("logic pending, ", "conditional"),
                                      ("logic pending=0; logic ", "unproven"),
                                      ("logic pending; initial pending=0; logic ", "unproven"),
                                      ("logic pending=d; logic ", "unproven"),
                                      ("bit pending; logic ", "unproven"),
                                      ("logic pending=1; logic ", "violated")):
            with self.subTest(declaration=declaration), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "startup.sv")
                rtl.write_text(text.replace("logic pending, ", declaration))
                _, (row,) = self.payload("startup", rtl=[rtl])
                self.assertEqual(row["hold_check"]["status"], expected)

    @staticmethod
    def task_capture(guard, task, call, width=8):
        return f"""
module transfer(input logic clk_a, clk_b, rst_n, send, input logic [7:0] d, output logic [{width-1}:0] q);
    logic req, ack, a1, a2, b1, b2;
    logic [7:0] data_a;
    logic [{width-1}:0] data_b;
    wire ready = req == a2;
    always_ff @(posedge clk_a)
        if (!rst_n) begin req <= 0; a1 <= 0; a2 <= 0; data_a <= 0; end
        else begin
            a1 <= ack; a2 <= a1;
            if (send && ready) req <= ~req;
            if ({guard}) data_a <= d;
        end
    {task}
    always_ff @(posedge clk_b)
        if (!rst_n) begin b1 <= 0; b2 <= 0; ack <= 0; data_b <= 0; end
        else begin
            b1 <= req; b2 <= b1; ack <= b2;
            if (b2 != ack) {call};
        end
    assign q = data_b;
endmodule
"""

    def test_task_capture(self):
        # The receiver gate and source must survive substitution of the actual argument.
        def store(formal, value):
            return f"task automatic store({formal}); begin data_b <= {value}; end endtask"

        direct = store("input logic [7:0] x", "x")
        nested = direct + """
    task automatic receive_word(input logic [7:0] payload);
        logic [7:0] tmp;
        tmp = payload;
        store(tmp);
    endtask"""
        for task, call in (
            (direct, "store(data_a)"),
            (store("input logic [15:0] x", "x"), "store(data_a)"),
            (store("input logic [7:0] x", "x + 8'd0"), "store(data_a)"),
            (store("", "data_a"), "store()"),
            (nested, "receive_word(data_a)"),
        ):
            for guard, expected in (("send", "violated"), ("send && ready", "proven")):
                with self.subTest(guard=guard, task=task), tempfile.TemporaryDirectory() as tmp:
                    rtl = Path(tmp, "task.sv")
                    rtl.write_text(self.task_capture(guard, task, call))
                    code, (row,) = self.payload("transfer", "--strict", rtl=[rtl])
                    self.assertEqual(row["hold_check"]["status"], expected)
                    self.assertEqual(code > 0, expected == "violated")

    def task_routes(self, task, call):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "routes.sv")
            rtl.write_text(f"""
module dut(input logic clk_a, clk_b, d, other, output logic q);
    logic src, here, dummy;
    always_ff @(posedge clk_a) src <= d;
    always_ff @(posedge clk_b) here <= other;
    {task}
    always_ff @(posedge clk_b) {call};
endmodule
""")
            _, rows = self.crossings("dut", rtl=[rtl])
            return [(r["dest"], r["category"]) for r in rows if r["source"] == "dut.src"]

    def test_task_register_writes(self):
        for body in ("if (other) q <= a; else q <= 1'b0;",
                     "q <= a; dummy <= here;",
                     "begin dummy <= a; if (other) q <= a; end"):
            task = f"task automatic load(input logic a); {body} endtask"
            with self.subTest(body=body):
                expected = [("dut.q", "VIOLATION")]
                if "dummy <= a" in body:
                    expected.append(("dut.dummy", "VIOLATION"))
                self.assertCountEqual(self.task_routes(task, "load(src)"), expected)
                self.assertEqual(self.task_routes(task, "load(here)"), [])

        task = "task automatic load(input logic en, a); if (!en) q <= a; endtask"
        for call in ("load(other, src)", "load(src, here)"):
            with self.subTest(call=call):
                self.assertEqual(self.task_routes(task, call), [("dut.q", "VIOLATION")])
        self.assertEqual(self.task_routes(task, "load(other, here)"), [])

        # A task-local enable must still participate in the hold proof.
        task = "task automatic store(input logic [7:0] x); if (b2 != ack) data_b <= x; endtask"
        for guard, expected in (("send", "violated"), ("send && ready", "proven")):
            with self.subTest(guard=guard), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "store.sv")
                design = self.task_capture(guard, task, "store(data_a)")
                path.write_text(design.replace("if (b2 != ack) store", "store"))
                _, (row,) = self.payload("transfer", rtl=[path])
                self.assertEqual(row["hold_check"]["status"], expected)

    def test_task_input_expressions(self):
        identity = "function automatic logic passbit(input logic x); return x; endfunction"
        for body in ("q <= a;", "q <= a ^ 1'b1;"):
            task = f"{identity} task automatic load(input logic a); {body} endtask"
            for fn in ("$signed", "$unsigned", "passbit"):
                with self.subTest(body=body, fn=fn):
                    routes = self.task_routes(task, f"load({fn}(src))")
                    self.assertEqual(routes, [("dut.q", "VIOLATION")])
                    self.assertEqual(self.task_routes(task, f"load({fn}(here))"), [])

        task = "task automatic load(input logic a); if (other) q <= a; else dummy <= a; endtask"
        self.assertCountEqual(self.task_routes(task, "load($unsigned($signed(src)))"),
                              [("dut.q", "VIOLATION"), ("dut.dummy", "VIOLATION")])
        self.assertEqual(self.task_routes(task, "load($unsigned(here))"), [])

    def test_task_output_case_replays_each_call(self):
        task = """
    task automatic choose(input logic c, a, b, output logic x);
        case (c)
            1: x = a;
            default: x = b;
        endcase
    endtask"""
        for selector, live in (("1'b1", True), ("1'b0", False), ("other", True)):
            with self.subTest(selector=selector):
                routes = self.task_routes(task, f"choose({selector}, src, here, q)")
                self.assertEqual(routes, [("dut.q", "VIOLATION")] if live else [])

        # Calls share a body. A constant selector on the first must not
        # determine the second. A variable case item also keeps both paths.
        for first in (0, 1):
            call = (f"begin choose(1'b{first}, src, here, q); "
                    f"choose(1'b{1 - first}, src, here, dummy); end")
            self.assertEqual(self.task_routes(task, call), [("dut.q" if first else "dut.dummy", "VIOLATION")])
        dynamic = task.replace("case (c)", "case (1'b1)").replace("1: x", "c: x")
        self.assertEqual(self.task_routes(dynamic, "choose(other, src, here, q)"), [("dut.q", "VIOLATION")])
        self.assertEqual(self.task_routes(dynamic, "choose(1'b0, src, here, q)"), [])

    def test_task_output_binds_four_state_guards_before_selecting_a_route(self):
        for select, live in (("if (c) x = a; else x = b;", "1"),
                             ("case (c) 1'bz: x = a; default: x = b; endcase", "z"),
                             ("case (1'b1) c: x = a; default: x = b; endcase", "1"),
                             ("x = c ? a : b;", "1xz")):
            task = f"task automatic choose(input logic c, a, b, output logic x); {select} endtask"
            for state in "01xz":
                with self.subTest(select=select, state=state):
                    routes = self.task_routes(task, f"choose(1'b{state}, src, here, q)")
                    self.assertEqual([dest for dest, _ in routes], ["dut.q"] if state in live else [])

    def test_task_in_another_instance(self):
        # A hierarchical write to u.data_b must never appear on the parent's data_b.
        design = self.task_capture("send", "box u();", "u.store(data_a)")
        design = design.replace("data_b <= 0", "u.data_b <= 0").replace("q = data_b", "q = u.data_b")
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "task.sv")
            rtl.write_text(design + """
module box;
    logic [7:0] data_b;
    task automatic store(input logic [7:0] x); data_b <= x; endtask
endmodule
""")
            subprocess.run([BINARY, "cdc", "--top", "transfer", rtl, "--format", "json", "-o", "out", "-q"],
                           cwd=tmp, capture_output=True, check=False, timeout=10)
            rows = json.loads(Path(tmp, "out/cdc_report.json").read_text())["crossings"]
            self.assertFalse(any(r["dest"].split("[")[0] == "transfer.data_b" for r in rows))

    def test_held_payload_is_proven(self):
        self.assertGreater(len(tops("held")), 35)
        # Findings of their own: a valid bit that belongs to a wide register, a bus or a bit that looks
        # like a synchronizer, a first stage with a reset and an inverter, an asynchronous clear from the
        # other clock, a signal that two synchronizers copy, two synchronizers whose outputs meet, and a
        # gate on a divider that can stop, which counts as a clock of its own.
        others = {"held_struct": 1, "held_pipeline": 1, "held_early_use": 1, "held_inverted_stage": 1,
                  "held_pulse_clear": 1, "held_in_order": 2, "held_copied_reset": 2, "held_divided_gate": 4}
        for top in tops("held"):
            with self.subTest(top=top):
                code, rows = self.payload(top, "--strict")
                self.assertEqual({r["hold_check"]["status"] for r in rows}, {"proven"})
                self.assertEqual(code, others.get(top, 0))

    def test_register_that_is_not_read_is_no_crossing(self):
        for top, reason in (("held_other_entry", "No bit of data_a reaches data_b."),
                            ("held_own_entry", "No bit of data_a[0] reaches data_b.")):
            with self.subTest(top=top):
                _, rows = self.payload(top)
                excluded, = [r for r in rows if r["hold_check"]["reason"] == reason]
                self.assertEqual(excluded["hold_check"].get("path_exclusion"), "no_bit_path")
                self.assertIn("binary model", excluded["rationale"])
                self.assertIn("bit", excluded["recommendation"])

    def test_payload_that_can_change_is_reported(self):
        self.assertGreater(len(tops("run")), 35)
        for top in tops("run"):
            with self.subTest(top=top):
                code, rows = self.payload(top)
                violated = [r for r in rows if r["hold_check"]["status"] == "violated"]
                self.assertEqual(len(violated), 1)
                if violated[0]["category"] == "VIOLATION":
                    self.assertGreater(code, 0)
                self.assertGreater(self.payload(top, "--strict")[0], 0)

    def test_trace_names_the_inputs_that_the_design_needs(self):
        # A step can depend on registers that do not matter for the verdict, and on inputs that are 0.
        for top, step in (("run_mode", "clk_a edge: aux=1, d[0]=1, data_a[0] changes"),
                          ("run_two_events", "clk_a edge: aux=1, d[0]=1, send=1, req 1->0, data_a[0] changes"),
                          ("run_async_load", "clk_a edge: send=1, req_a 0->1"),
                          ("run_any_mode", "clk_a edge: if mode=0, send=1, req 0->1, state[1] 0->1"),
                          ("run_muxed_clear", "clk_b edge: pick=1, pin=0, ack 1->0"),
                          ("run_mixed_clear", "clk_b edge: clr_n=0, r2 still reads r1=1, ack 1->0, r1 1->0"),
                          ("run_low_set", "clk_b edge: set_n=1, then set_n=0, again 0->1, u_rx.u_sync.q 0->1"),
                          ("run_early_pin", "between edges: aux=1, open 0->1"),
                          ("run_early_pin", "clk_b edge: count[0:1] 01->10, u_open.q 0->1"),
                          ("run_request_pin", "clk_b edge: aux=0, r1 1->0, r2 0->1"),
                          ("run_clock_bits", "clk[1] edge: u_rx.u_sync.m 0->1"),
                          ("run_soft_reset", ("clk_a edge: d[0]=1, send=1, tx_rst=0, busy 0->1, req 1->0, "
                                             "data_a[0] changes")),
                          ("run_quiet_pin", "clk_a edge: send=0, req 0->1"),
                          ("run_seen_pin", ("clk_a edge: aux=1, d[0]=1, data_a[0] still reads seen=0, "
                                           "req still reads seen=0, req 1->0, seen 0->1, data_a[0] changes")),
                          ("run_first_word", "clk_a edge: stop_n=1, req 0->1"),
                          ("run_cleared_twice", "ok still reads live=1"),
                          ("run_mode_race", "clk_a edge: aux=1, req still reads mode=1, req 0->1"),
                          ("run_set_and_clear", ("clk_b edge: aux=0, r1 still reads busy=1, stop_n=0, busy 1->0, "
                                                "r1 0->1")),
                          ("run_split_release", ("clk_a edge: aux=1, first samples aux=0, send=1, then aux=0, "
                                                "first 0->1, u_tx.req 0->1")),
                          # The latch of the clock gate and the flop behind it read different values.
                          ("run_own_gate", ("clk_b edge: u_on.held still reads data_a=0, data_b captures data_a, "
                                           "which changed since the previous clk_b edge")),
                          ("run_own_opening", ("clk_b edge: data_b still reads data_a=0, "
                                              "the next value of data_b depends on data_a, "
                                              "which changed since the previous clk_b edge")),
                          ("run_opposite_gate", ("clk_b edge: u_on.held still reads data_a=0, "
                                                "the next value of data_b depends on control signal data_a, "
                                                "which changed since the previous clk_b edge"))):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                if " edge" in step:
                    self.assertIn(step, row["hold_check"]["trace"])
                else:
                    self.assertIn(step, ", ".join(row["hold_check"]["trace"]))

    def test_trace_can_be_repeated(self):
        # The input values were checked against a simulation of the RTL.
        for top, trace in (
                ("run_request_clear", [
                    "clk_a edge: send=1, req_a 0->1",
                    "clk_b edge: r1 0->1",
                    "clk_b edge: r2 0->1",
                    "clk_b edge: ack_b 0->1",
                    "clk_a edge: a1 0->1",
                    "clk_a edge: a2 0->1, req_a 1->0",
                    "clk_a edge: d[0]=1, send=1, data_a[0] changes",
                    "clk_b edge: data_b captures data_a[0], which changed since the previous clk_b edge"]),
                ("run_two_synchronizers", [
                    "clk_a edge: send=1, u_tx.req_q 0->1",
                    "clk_b edge: u_take.m still reads u_tx.req_q=0, u_answer.m 0->1",
                    "clk_b edge: u_answer.q 0->1, u_take.m 0->1",
                    "clk_b edge: ack_b 0->1, u_take.q 0->1",
                    "clk_a edge: u_tx.u_sync.m 0->1",
                    "clk_a edge: u_tx.u_sync.q 0->1",
                    "clk_a edge: d[0]=1, send=1, u_tx.req_q 1->0, u_tx.data_a[0] changes",
                    "clk_b edge: data_b captures u_tx.data_a[0], which changed since the previous clk_b edge"]),
                ("run_clear_pin", [
                    "clk_a edge: clr_n=1, send=1, req 0->1",
                    "clk_b edge: clr_n=1, u_rx.u_sync.m 0->1",
                    "clk_b edge: clr_n=1, then clr_n=0, req 1->0, u_rx.u_sync.q 0->1",
                    "clk_a edge: d[0]=1, send=1, data_a[0] changes",
                    "clk_b edge: u_rx.data_b captures data_a[0], which changed since the previous clk_b edge"]),
                ("run_set_pin", [
                    "clk_a edge: then aux=1, go 0->1",
                    "clk_a edge: aux=0, go 1->0, req 0->1",
                    "clk_b edge: u_rx.u_sync.m 0->1",
                    "clk_b edge: then aux=1, go 0->1, u_rx.u_sync.q 0->1",
                    "clk_a edge: aux=0, d[0]=1, go 1->0, req 1->0, data_a[0] changes",
                    "clk_b edge: u_rx.data_b captures data_a[0], which changed since the previous clk_b edge"])):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                self.assertEqual(row["hold_check"]["trace"], trace)

    def test_early_fanout_names_both_samplers(self):
        original = RTL[0].read_text()
        for name in ("ack_b", "returned"):
            with self.subTest(ack=name), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "fanout.sv")
                text = original.replace("ack_b <= r2;", "ack_b <= r1;", 1).replace("ack_b", name)
                rtl.write_text(text)
                code, crossings = self.crossings("held_4phase", "--strict", rtl=[rtl])
                self.assertGreater(code, 0)
                self.assertEqual(sum(c["rule"] == "Ac_cdc05" for c in crossings), 1)
                hold, = (c["hold_check"] for c in crossings if c["dest"].endswith(".data_b") and "hold_check" in c)
                self.assertEqual(hold["status"], "unproven")
                self.assertEqual(hold["trace"], [])
                self.assertIn("r1 is used after 1 synchronizer stage", hold["reason"])
                copies = " and ".join(sorted([name, "r2"]))
                self.assertIn(f"{copies} sample r1 on the same clock edge", hold["reason"])
                self.assertIn("fanout_check", hold)
                fan = hold["fanout_check"]
                self.assertEqual((fan["source"], fan["stage"]), ("req_a", "r1"))
                self.assertEqual((fan["delayed_sampler"], fan["other_sampler"]), ("r2", name))
                self.assertIs(fan["old_value"], True)
                self.assertEqual(fan["startup"]["reset_inputs"], ["rst_n=0"])
                self.assertTrue(all(v.endswith("=0") for v in fan["startup"]["power_up"]))
                edges = [step.split()[0] for step in fan["trace"]]
                split = fan["split_edge"] - 1
                self.assertEqual(edges[split], "clk_b")
                previous = max(i for i in range(split) if edges[i] == "clk_b")
                self.assertGreater(previous, 0)
                self.assertEqual(edges[previous - 1], "clk_a")
                self.assertIn("data_b[0] 0->1 (capture)", fan["trace"][-1])
                self.check_split_replay(fan)

        _, (row,) = self.payload("open_one_stage")
        self.assertNotIn("fanout_check", row["hold_check"])
        self.assertNotIn("on the same clock edge", row["hold_check"]["reason"])

    def test_fanout_polarity(self):
        # Complement any subset of the three FF encodings, including
        # their reset and consumers. The decoded transfer stays identical.
        original = RTL[0].read_text().split("endmodule", 1)[0] + "endmodule"
        for mask in range(8):
            with self.subTest(mask=mask), tempfile.TemporaryDirectory() as tmp:
                stage, capture, ack = (bool(mask & bit) for bit in (1, 2, 4))
                text = original.replace("ack_b <= r2;", "ack_b <= r1;")
                for name, invert in (("r1", stage), ("r2", capture), ("ack_b", ack)):
                    if invert:
                        text = text.replace(f"{name} <= 1'b0", f"{name} <= 1'b1")
                for target, source, invert in (("r1", "req_a", stage), ("r2", "r1", stage ^ capture),
                                               ("ack_b", "r1", stage ^ ack), ("a1", "ack_b", ack)):
                    if invert:
                        text = text.replace(f"{target} <= {source};", f"{target} <= !{source};")
                if capture:
                    text = text.replace("if (r2)", "if (!r2)")
                rtl = Path(tmp, "polarity.sv")
                rtl.write_text(text)
                run = subprocess.run([BINARY, "cdc", "--top", "held_4phase", rtl, "--format", "all",
                                      "-o", tmp, "-q"], check=False, capture_output=True)
                self.assertNotEqual(run.returncode, 255, run.stderr)
                rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
                hold, = (r["hold_check"] for r in rows if r["dest"].endswith(".data_b") and "hold_check" in r)
                self.assertEqual(hold["status"], "unproven")
                self.assertIn("fanout_check", hold)
                fan = hold["fanout_check"]
                self.assertEqual((fan["delayed_sampler"], fan["other_sampler"]), ("r2", "ack_b"))
                self.assertIs(fan["old_value"], not stage)
                self.assertIs(fan.get("delayed_value", fan["old_value"]), not capture)
                self.assertIs(fan.get("other_value", not fan["old_value"]), ack)
                self.assertIn(f"r2={int(not capture)} and ack_b={int(ack)} at edge {fan['split_edge']}",
                              Path(tmp, "cdc_report.md").read_text())
                self.check_split_replay(fan, stage)

    def check_split_replay(self, fan, stage_inverted=False):
        # Replay the low bit of held_4phase with ack_b connected to r1.
        for mode in ("split", "both new", "both old"):
            req = a1 = a2 = data = r1 = r2 = ack = received = False
            previous = None
            violations = []
            for edge, line in enumerate(fan["trace"], 1):
                if line.startswith("clk_a "):
                    if not req and not a2 and "send=1" in line:
                        req, data = True, "d[0]=1" in line
                    elif a2:
                        req = False
                    a1, a2 = ack, a1
                    continue
                if r2:
                    if previous is not None and previous != data and received != data:
                        violations.append(edge)
                    received = data
                previous = data
                r1, r2, ack = req, r1, r1
                if edge == fan["split_edge"]:
                    old = fan["old_value"] ^ stage_inverted
                    self.assertNotEqual(r2, old)
                    if mode != "both new":
                        r2 = old
                    if mode == "both old":
                        ack = r2
            self.assertEqual(violations, [len(fan["trace"])] if mode == "split" else [], mode)

    def test_short_reset_before_split(self):
        # The two samplers agree in all three witnesses. If warm_b
        # contributes to ready, the reset edge order selects the failure.
        original = (HOLD / "short_reset.sv").read_text()
        for ready, first in (("warm", "clk_a"), ("warm || warm_b", "clk_a"), ("warm || !warm_b", "clk_b")):
            with self.subTest(ready=ready), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "reset.sv")
                rtl.write_text(original.replace("ready <= warm;", f"ready <= {ready};"))
                _, (row,) = self.payload("short_reset", "--strict", rtl=[rtl])
                self.assertEqual((row["rule"], row["category"]), ("Ac_cdc15", "CAUTION"))
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "conditional", hold)
                self.assertNotIn("fanout_check", hold)
                boot = hold["initial_state_reachability"]
                self.assertEqual(boot["reset_inputs"], ["rst_n=0"])
                self.assertEqual(boot["reset_edges"], [first, "clk_b" if first == "clk_a" else "clk_a"])
                self.assertIn("warm=0", boot["power_up"])
                self.assertIn("warm=1", boot["release_state"])
                self.assertIn("ready=0", boot["release_state"])
                trace = hold["trace"]
                self.assertEqual([line.split()[0] for line in trace], ["clk_" + c for c in "abbaaab"])
                self.assertIn("aux=1", trace[-2])
                self.assertIn("data_b 0->1 (capture)", trace[-1])

    def test_intermediate_reset_lengths(self):
        # One zero moves through the write guard. Checking only one
        # and eight pairs misses the sole vulnerable release.
        original = (HOLD / "short_reset.sv").read_text()
        for pairs in range(2, 8):
            with self.subTest(pairs=pairs), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "window.sv")
                text = original.replace("logic warm = 0,", f"logic [{pairs-1}:0] warm = 0; logic")
                text = text.replace("warm <= 1;", f"warm <= {{warm[{pairs-2}:0], 1'b1}};")
                rtl.write_text(text.replace("ready <= warm;", f"ready <= warm[{pairs-1}] || !warm[{pairs-2}];"))
                _, (row,) = self.payload("short_reset", rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "conditional", hold)
                self.assertNotIn("fanout_check", hold)
                boot = hold["initial_state_reachability"]
                self.assertEqual(boot["reset_edges"], ["clk_a", "clk_b"] * pairs)
                self.assertIn("ready=0", boot["release_state"])
                self.assertEqual(len(hold["trace"]), 7)

    def test_short_reset_free_power_up(self):
        # Only an initial one on warm can permit the auxiliary write.
        base = (HOLD / "short_reset.sv").read_text().replace("warm <= 1;", "warm <= 0;")
        base = base.replace("ready <= warm;", "ready <= !warm;")
        for free in (True, False):
            with self.subTest(free=free), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "reset.sv")
                rtl.write_text(base.replace("warm = 0", "warm") if free else base)
                _, (row,) = self.payload("short_reset", rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "conditional" if free else "unproven")
                if free:
                    boot = hold["initial_state_reachability"]
                    self.assertIn("warm=1", boot["power_up"])
                    self.assertIn("warm=0", boot["release_state"])
                else:
                    self.assertIn("fanout_check", hold)

    def test_short_reset_ignores_direct_load(self):
        # Only the bit that loads on every edge has the extra write.
        text = (HOLD / "short_reset.sv").read_text().replace("logic data_b", "logic [1:0] data_b")
        text = text.replace("data_a, seen;", "seen; logic [1:0] data_a;")
        text = text.replace("!ready) data_a <= d;", "!ready) data_a[1] <= d;")
        text = text.replace("data_a <= d;", "data_a <= {d, d};")
        text = text.replace("data_b <= data_a;", "data_b[0] <= data_a[0]; data_b[1] <= data_a[1];")
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "direct.sv")
            rtl.write_text(text)
            _, (row,) = self.payload("short_reset", rtl=[rtl])
            hold = row["hold_check"]
            self.assertEqual(hold["status"], "unproven")
            self.assertIn("data_b[0]", hold["fanout_check"]["trace"][-1])

    def test_fanout_reports_the_replay_diagram_limit(self):
        _, (row,) = self.payload("fanout_retry", "--hold-bdd-nodes", "8192",
                                 rtl=[HOLD / "fanout_retry.sv"])
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "unproven")
        self.assertNotIn("fanout_check", hold)
        limit = hold["resource_limit"]
        self.assertEqual(limit["phase"], "fanout_sensitivity")
        self.assertEqual((limit["kind"], limit["limit"]), ("bdd_nodes", 8192))

    def test_fanout_retries_rejected_control(self):
        # At the first possible capture both-old also fails. A different
        # input or one extra receiving edge can isolate the split.
        original = (HOLD / "fanout_retry.sv").read_text()
        for gate, length in (("aux", 12), ("age[4]", 13), ("1'b0", None)):
            with self.subTest(gate=gate), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "retry.sv")
                rtl.write_text(original.replace("!age[4]", f"!{gate}"))
                _, (row,) = self.payload("fanout_retry", rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "unproven")
                self.assertNotIn("step_limit", hold)
                self.assertNotIn("stopped", hold["reason"])
                self.assertEqual("fanout_check" in hold, length is not None, hold)
                if length is None:
                    continue
                fan = hold["fanout_check"]
                self.assertEqual(len(fan["trace"]), length)
                self.assertEqual(fan["startup"]["reset_edges"], ["clk_a", "clk_b"])
                self.assertEqual((fan["delayed_sampler"], fan["other_sampler"]), ("r2", "ack_b"))
                self.assertIs(fan["old_value"], True)
                if gate == "aux":
                    self.assertIn("aux=1", fan["trace"][-1])
                else:
                    self.assertEqual(sum(line.startswith("clk_b ") for line in fan["trace"]), 6)

    def test_packed_fanout_checks_each_handshake(self):
        original = (HOLD / "packed_fanout.sv").read_text()
        for levels in range(4):
            with self.subTest(levels=levels), tempfile.TemporaryDirectory() as tmp:
                text = original
                for bit in range(2):
                    if levels & (1 << bit):
                        text = text.replace(f" && !seen[{bit}]", "")
                rtl = Path(tmp, "packed.sv")
                rtl.write_text(text)
                _, (row,) = self.payload("packed_fanout", rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "unproven")
                self.assertEqual("fanout_check" in hold, bool(levels), hold)
                if levels:
                    lane = 0 if levels & 1 else 1
                    fan = hold["fanout_check"]
                    self.assertIn(f"r1[{lane}] is used", hold["reason"])
                    for key, name in (("source", "req_a"), ("stage", "r1"), ("delayed_sampler", "r2"),
                                      ("other_sampler", "ack_b")):
                        self.assertEqual(fan[key], f"{name}[{lane}]")
                    self.assertIn(f"data_b[{lane}] 0->1 (capture)", fan["trace"][-1])

    def test_fanout_pipeline(self):
        # The backward search must keep replay roots while discarding temporary nodes.
        _, (row,) = self.payload("split_pipeline", rtl=[HOLD / "fanout.sv"])
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "unproven")
        self.assertIn("fanout_check", hold, hold["reason"])
        fan = hold["fanout_check"]
        self.assertEqual((fan["source"], fan["stage"]), ("req[2]", "r1"))
        self.assertEqual((fan["split_edge"], len(fan["trace"])), (13, 19))

    def test_fanout_does_not_hide_ordinary_violation(self):
        original = (HOLD / "mixed_fanout.sv").read_text()
        for order in ("[0:1]", "[1:0]"):
            with self.subTest(order=order), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "mixed.sv")
                rtl.write_text(original.replace("[1:0]", order))
                _, (row,) = self.payload("mixed_fanout", rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "violated", hold)
                self.assertNotIn("fanout_check", hold)
                self.assertEqual(len(hold["trace"]), 7)
                self.assertIn("aux=1", hold["trace"][-2])
                self.assertIn("data_b captures data_a[1]", hold["trace"][-1])

    def test_mixed_lane_capture_modes(self):
        # Shortest ordinary counterexamples from independent RTL state traversal.
        # A pulsed acknowledgement can release the sender without an extra write.
        base = (HOLD / "mixed_fanout.sv").read_text()
        chain = base.replace("r2, r1, r1, req_a", "r2, r1, r2, req_a")
        inverted = base.replace("r2, r1, r1, req_a", "r2, !r1, r1, req_a").replace("r2 = 0", "r2 = 1")
        inverted = inverted.replace("r2 && !seen", "!r2 && seen").replace("if (r2)", "if (!r2)")
        for mode, design, length in (
                ("parallel", base, 7),
                ("chain", chain, 8),
                ("early", chain.replace("r2 && !seen", "r1 && !r2"), 8),
                ("first", base.replace("r2 && !seen", "r1 && !r2"), 7),
                ("one", chain.replace("r2 && !seen", "r1"), 8),
                ("phase", base.replace("r2 && !seen", "r1 && r2"), 7),
                ("inverted", inverted, 7),
                ("pulse", base.replace("r1, r1, req_a", "r1, r1 && !seen, req_a"), 7)):
            for extra in (True, False):
                with self.subTest(mode=mode, extra=extra), tempfile.TemporaryDirectory() as tmp:
                    rtl = Path(tmp, "mixed.sv")
                    rtl.write_text(design if extra else design.replace("if (aux && a2) data_a[1] <= d;", ""))
                    _, (row,) = self.payload("mixed_fanout", rtl=[rtl])
                    hold = row["hold_check"]
                    self.assertEqual("fanout_check" in hold, mode in ("parallel", "inverted") and not extra)
                    if extra or mode == "pulse":
                        self.assertEqual(hold["status"], "violated", hold)
                        self.assertEqual(len(hold["trace"]), length if extra else 10)
                        self.assertIn("captures data_a[1]", hold["trace"][-1])
                    else:
                        self.assertEqual(hold["status"], "proven" if mode == "chain" else "unproven")

    def test_direct_lane_preserves_early_capture_reason(self):
        text = (HOLD / "mixed_fanout.sv").read_text().replace("if (r2) data_b[1]", "data_b[1]")
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "direct.sv")
            rtl.write_text(text)
            _, (row,) = self.payload("mixed_fanout", rtl=[rtl])
            self.assertIn("hold_check", row)
            hold = row["hold_check"]
            self.assertEqual(hold["status"], "unproven")
            self.assertIn("sample r1 on the same clock edge", hold["reason"])

    def test_grouped_capture_guards(self):
        # The OR of two complementary enables is true. Neither lane
        # captures every edge. A separate direct load must not mask them.
        base = (HOLD / "mixed_fanout.sv").read_text().replace("[1:0]", "[2:0]")
        base = base.replace("{d, d}", "{d, d, d}").replace("if (aux && a2) data_a[1] <= d;", "")
        for parallel in (True, False):
            for guard1, guard2, bit in (("if (aux)", "else", 1), ("if (aux)", "if (aux)", 1),
                                        ("", "if (aux)", 2), ("", "", None)):
                with self.subTest(parallel=parallel, guards=(guard1, guard2)), tempfile.TemporaryDirectory() as tmp:
                    text = base if parallel else base.replace("r2, r1, r1, req_a", "r2, r1, r2, req_a")
                    rtl = Path(tmp, "group.sv")
                    rtl.write_text(text.replace("if (r2) data_b[1] <= data_a[1];",
                                                f"{guard1} data_b[1] <= data_a[1]; {guard2} data_b[2] <= data_a[2];"))
                    _, rows = self.crossings("mixed_fanout", rtl=[rtl])
                    row, = (c for c in rows if c["dest"].endswith(".data_b") and c["rule"] != "Ac_cdc12")
                    if bit is None and not parallel:
                        self.assertNotIn("hold_check", row)
                        continue
                    self.assertIn("hold_check", row)
                    hold = row["hold_check"]
                    if bit is None:
                        self.assertEqual(hold["status"], "unproven")
                    else:
                        self.assertEqual(hold["status"], "violated")
                        # The ordinary trace starts at the stable initial
                        # value. A preceding idle B edge leaves it unchanged.
                        self.assertEqual(len(hold["trace"]), 2)
                        self.assertIn(f"captures data_a[{bit}]", hold["trace"][-1])

    def test_checked_direct_capture_depth_matches_replayed_late_changes(self):
        bench = HOLD.parents[2] / "bench/data_hold/direct"
        with (bench / "expected.csv").open() as stream:
            cases = list(csv.DictReader(stream))
        for case in cases:
            wait, change, capture = (int(case[k]) for k in ("wait", "change", "capture"))
            for depth in (capture - 1, capture):
                with self.subTest(wait=wait, depth=depth):
                    _, rows = self.crossings("late", "-G", f"Wait={wait}", "--data-hold-direct", "late.stage1",
                                             "--data-hold-depth", str(depth), rtl=[bench / "late.sv"])
                    hold, = [r["hold_check"] for r in rows if "hold_check" in r]
                    self.assertTrue(hold["direct_diagnostic"])
                    if depth < capture:
                        self.assertEqual(hold["status"], "unproven")
                        self.assertEqual(hold["resource_limit"]["peak_rings"], depth)
                        self.assertNotIn("capture_window", hold)
                    else:
                        self.assertEqual(hold["status"], "violated")
                        window = hold["capture_window"]
                        self.assertIsNone(window["previous_clock_step"])
                        self.assertEqual((window["change_step"], window["capture_step"]), (change, capture))

    def test_capture_role_uses_the_selected_source_and_receiver_bits(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "design.sv"
            for case in role_cases():
                source.write_text(case.rtl(local=True))
                with self.subTest(case=case.name, mode="local"):
                    self.assertEqual(self.crossings("top", rtl=[source]), (0, []))
                source.write_text(case.rtl())
                for mode, args in (("plain", []), ("graph", ["--network-json"]),
                                   ("extended", ["--extended-checks", "--network-json",
                                                 "--data-hold-vcd", tmp])):
                    code, rows = self.crossings("top", *args, rtl=[source])
                    with self.subTest(case=case.name, mode=mode):
                        self.assertEqual(code, 1 + case.separate)
                        self.assertEqual({r["source"] for r in rows},
                                         {"top.payload", "top.sel"} if case.separate else {"top.payload"})
                    for row in rows:
                        with self.subTest(case=case.name, mode=mode, source=row["source"]):
                            self.assertEqual((row["rule"], row["severity"]), ("Ac_cdc01", "high"))
                            self.assertEqual(row["category"], "VIOLATION")
                            hold = row["hold_check"]
                            self.assertEqual(hold["status"], "violated")
                            window = hold["capture_window"]
                            src, dst = window["source_bit"], window["receiver_bit"]
                            control = case.roles()[src, dst] == "control"
                            self.assertEqual(window["role"], "dependency" if control else "copy")
                            self.assertIs(window.get("control_only", False), control)
                            if control:
                                for detail in (hold["reason"], hold["trace"][-1]):
                                    self.assertIn(f"{dst} depends on control signal {src}", detail)
                            else:
                                self.assertIn("q captures " + src, hold["trace"][-1])
                            if mode == "extended":
                                self.assertTrue(Path(hold["vcd"]).is_file())
                                self.assertEqual(hold["vcd_change_step"], window["change_step"])
                                self.assertEqual(hold["vcd_capture_step"], window["capture_step"])

    def test_capture_window_links_the_selected_bits_without_a_waveform(self):
        for top, src, dst, role, prev, change, capture in (
            ("run_bit", "data_a", "data_b[0]", "copy", 3, 4, 5),
            ("open_nested_count", "u_tx.data_a[0]", "u_rx.data_b[0]", "dependency", 4, 7, 8),
            ("run_raw_request", "data_a[0]", "data_b[0]", "copy", None, 1, 3),
        ):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                hold = row["hold_check"]
                self.assertNotIn("vcd", hold)
                self.assertNotIn("direct_diagnostic", hold)
                self.assertEqual(hold.get("capture_window"), {
                    "source_bit": src, "receiver_bit": dst, "role": role, "dest_clock": "clk_b",
                    "previous_clock_step": prev, "change_step": change, "capture_step": capture,
                })
                for text in (hold["reason"], hold["trace"][-1]):
                    if prev is None:
                        self.assertIn("before the first clk_b edge", text)
                        self.assertNotIn("previous", text)
        _, (failed,) = self.payload("run_bit", "--data-hold-depth", "1")
        self.assertEqual(failed["hold_check"]["status"], "unproven")
        self.assertNotIn("capture_window", failed["hold_check"])

    def test_direct_diagnostic_preserves_crossing_and_replays_usb_startup(self):
        target = ("--data-hold-direct", "usb_startup.stage1")
        for fixed in (False, True):
            with self.subTest(fixed=fixed), tempfile.TemporaryDirectory() as tmp:
                args = ["--sgdc", STARTUP / ("open.sgdc" if fixed else "clocks.sgdc"),
                        "--data-hold-periodic", "--strict"]
                if not fixed:
                    args.extend(["-D", "DIRECT"])
                rtl = [STARTUP / "usb_startup.sv"]
                code, original = self.run_report("usb_startup", *args, rtl=rtl)
                self.assertEqual(code, 1)
                self.assertNotIn("hold_check", original["crossings"][0])
                code, report = self.run_report("usb_startup", *args, *target, "--data-hold-vcd", tmp, rtl=rtl)
                self.assertEqual(code, 1)
                row, = report["crossings"]
                check = row.pop("hold_check")
                self.assertEqual(original.pop("data_hold_summary")["direct_without_check"], 1)
                self.assertEqual(report.pop("data_hold_summary")["violated"], 1)
                self.assertEqual(report, original)
                self.assertEqual(check["status"], "violated")
                self.assertIn("Direct capture", check["reason"])
                self.assertIn("before the first sys_clk edge", check["reason"])
                self.assertIn("before the first sys_clk edge", check["trace"][-1])
                self.assertNotIn("previous", check["trace"][-1])
                p = check["periodic"]
                self.assertEqual(p["status"], "violated")
                self.assertEqual(p["original_edges"], "S" * 9 + "D")
                self.assertFalse(p["original_order_possible"])
                # USU, with one additional reset step in expected.csv.
                self.assertEqual(p["edges"], "SDSSDSSDSSDSSD")
                self.assertEqual((p["vcd_change_step"], p["vcd_capture_step"]), (13, 14))
                self.assertIn("previous sys_clk edge", p["trace"][-1])
                self.assertIs(check.get("direct_diagnostic"), True)
                for probe, prev, change, capture in ((check, None, 9, 10), (p, 11, 13, 14)):
                    window = probe["capture_window"]
                    self.assertEqual(window, {
                        "source_bit": "link_state_q[0]", "receiver_bit": "stage1[0]",
                        "role": "copy", "dest_clock": "sys_clk", "previous_clock_step": prev,
                        "change_step": change, "capture_step": capture,
                    })
                    self.assertEqual(window["change_step"], probe["vcd_change_step"])
                    self.assertEqual(window["capture_step"], probe["vcd_capture_step"])
                samples = [line for line in p["trace"] if line.startswith("usb_clk edge")]
                self.assertEqual(len(samples), 9)
                self.assertTrue(all("vbus=1" in line for line in samples[:6]))
                for evidence in (check, p):
                    self.assertIn("Direct capture", Path(evidence["vcd"]).read_text())
                    if fixed:
                        for enable in ("usb_run", "sys_run"):
                            self.assertIn(f"SGDC set_case_analysis fixes usb_startup.{enable} to 1.",
                                          evidence["assumptions"])

    def test_direct_diagnostic_preserves_stable_sources_and_overrides(self):
        clock = (STARTUP / "clocks.sgdc").read_text()
        no_resets = "".join(line for line in clock.splitlines(keepends=True) if not line.startswith("reset "))
        for status, options in (
            ("proven", {"sgdc": clock + "set_case_analysis -name vbus -value 0\n"}),
            ("unproven", {"sgdc": no_resets + "set_case_analysis -name vbus -value 0\n"}),
            ("violated", {"sgdc": clock, "waiver": 'waivers:\n  - {id: W, pattern: "*.link_state_q", reason: USB}\n'}),
            ("violated", {"sgdc": clock, "declare": 'declarations:\n  - id: D\n    kind: quasi-static\n'
                           '    signal: "usb_startup.link_state_q"\n    reason: USB\n'}),
        ):
            with self.subTest(options=options), tempfile.TemporaryDirectory() as tmp:
                args = ["-D", "DIRECT", "--strict", "--data-hold-vcd", tmp]
                rtl = [STARTUP / "usb_startup.sv"]
                before, original = self.run_report("usb_startup", *args, rtl=rtl, **options)
                code, report = self.run_report("usb_startup", *args, "--data-hold-direct=usb_startup.stage1",
                                               rtl=rtl, **options)
                self.assertEqual(code, before)
                row, = report["crossings"]
                if status == "proven":
                    # A declared reset already establishes this invariant
                    # during ordinary analysis. Selecting it must be a no-op.
                    check = row["hold_check"]
                    self.assertNotIn("direct_diagnostic", check)
                else:
                    check = row.pop("hold_check")
                    self.assertEqual(original.pop("data_hold_summary")["direct_without_check"], 1)
                    self.assertEqual(report.pop("data_hold_summary")[status], 1)
                self.assertEqual(check["status"], status)
                self.assertEqual(report, original)
                if status == "unproven":
                    self.assertIn("never changes", check["reason"])
                    self.assertNotIn("reset_invariant", check)
                    self.assertEqual(check["trace"], [])
                elif status == "proven":
                    self.assertEqual(code, 1)
                    self.assertTrue(check["reset_invariant"])
                    self.assertFalse(list(Path(tmp).glob("*.vcd")))
                    self.assertIn("SGDC set_case_analysis fixes usb_startup.vbus to 0.", check["assumptions"])
                else:
                    self.assertEqual(code, 0)

    def test_direct_diagnostic_respects_limits_and_exact_destination(self):
        with tempfile.TemporaryDirectory() as tmp:
            cmd = [BINARY, "cdc", "--top", "usb_startup", STARTUP / "usb_startup.sv",
                   "--sgdc", STARTUP / "clocks.sgdc", "--format", "json", "-o", "out", "-q"]

            def invoke(*args):
                report = Path(tmp, "out/cdc_report.json")
                report.unlink(missing_ok=True)
                proc = subprocess.run([*cmd, *args], cwd=tmp, text=True, capture_output=True, check=False)
                self.assertTrue(report.exists(), proc.stderr)
                return proc, json.loads(report.read_text())

            for target, extra in (("*.stage1", ["-D", "DIRECT"]), ("stage1", ["-D", "DIRECT"]),
                                  ("usb_startup.stage1", []),  # Already has a guarded check.
                                  ("usb_startup.stage1", ["-D", "DIRECT", "--sync-stages", "3"])):
                with self.subTest(target=target, extra=extra):
                    baseline, original = invoke(*extra)
                    proc, report = invoke(*extra, "--data-hold-direct", target)
                    self.assertEqual(proc.returncode, baseline.returncode, proc.stderr)
                    self.assertEqual(report, original)
                    self.assertIn("--data-hold-direct", proc.stderr)
                    self.assertIn("matched no", proc.stderr)
                    if not extra:
                        self.assertIn("already has a data-hold result", proc.stderr)
                        self.assertNotIn("Use the exact destination", proc.stderr)
                    if target != "usb_startup.stage1":
                        self.assertIn("Use the exact destination", proc.stderr)
            _, (limited,) = self.crossings("usb_startup", "-D", "DIRECT", "--data-hold-direct",
                                           "usb_startup.stage1", "--data-hold-depth", "2",
                                           rtl=[STARTUP / "usb_startup.sv"], sgdc=(STARTUP / "clocks.sgdc").read_text())
            self.assertEqual(limited["hold_check"]["status"], "unproven")
            self.assertEqual(limited["hold_check"]["resource_limit"]["kind"], "depth")
            all_cmd = [BINARY, "all", "--top", "usb_startup", "-D", "DIRECT", STARTUP / "usb_startup.sv",
                       "--cdc-sgdc", STARTUP / "clocks.sgdc", "--cdc-format", "json", "-o", "both", "-q",
                       "--cdc-data-hold-direct", "usb_startup.stage1", "--cdc-data-hold-periodic"]
            proc = subprocess.run(all_cmd, cwd=tmp, text=True, capture_output=True, check=False)
            self.assertNotEqual(proc.returncode, 255, proc.stderr)
            row, = json.loads(Path(tmp, "both/cdc/cdc_report.json").read_text())["crossings"]
            self.assertEqual(row["hold_check"]["periodic"]["status"], "violated")

    def test_direct_bus_checks_each_reader_and_respects_gates(self):
        _, (row,) = self.payload("run_own_gate")
        self.assertEqual(row["hold_check"]["status"], "violated")
        rtl = """
module bus_copy(input logic a, b, reset_n, en, input logic [15:0] d, output logic [15:0] data_b);
    logic [15:0] data_a;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge b or negedge reset_n)
        if (!reset_n) data_b <= '0;
        else begin
            data_b[14:0] <= data_a[14:0];
            LAST
        end
endmodule
"""
        for guard in ("", "if (en) "):
            with self.subTest(guard=guard), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "bus.sv")
                path.write_text(rtl.replace("LAST", guard + "data_b[15] <= data_a[15];"))
                _, rows = self.crossings("bus_copy", rtl=[path])
                row, = (r for r in rows if r["dest"] == "bus_copy.data_b" and r["source"] == "bus_copy.data_a")
                self.assertEqual(row.get("direct_capture", False), not guard, row)

    def test_direct_capture_matches_deasserted_data_for_each_reset_word(self):
        root = HOLD.parents[2] / "bench/data_hold/direct/resets"
        with (root / "labels.csv").open() as file:
            labels = list(csv.DictReader(file))
        for active in (0, 1):
            sgdc = ("current_design reset_copy\nclock -name clk_a -period 1 -domain A\n"
                    f"clock -name clk_b -period 4 -domain B\nreset -name rst -value {active} -async\n")
            for label in labels:
                direct = label["direct"] == "1"
                for word in range(16):
                    with self.subTest(reset=word, polarity=active, mode=label["behavior"]):
                        args = ["-D", "HIGH"] if active else []
                        if direct:
                            args.extend(["--data-hold-direct", "reset_copy.stage1", "--data-hold-periodic"])
                        _, rows = self.crossings("reset_copy", *args, "-G", f"Reset={word}",
                                                 "-G", "Mode=" + label["mode"], sgdc=sgdc,
                                                 rtl=[root / "reset_copy.sv"])
                        row, = (r for r in rows if r["dest"] == "reset_copy.stage1"
                                and r["source"] == "reset_copy.word_q")
                        self.assertEqual(row.get("direct_capture", False), direct)
                        if direct:
                            self.assertEqual((row["rule"], row["category"], row["sync_type"]),
                                             ("Ac_cdc04", "CAUTION", "two_ff"))
                            self.assertEqual(row["hold_check"]["status"], "violated")
                            self.assertEqual(row["hold_check"]["periodic"]["status"], "violated")

    def test_ack_copy_preserves_default_source_invariants(self):
        ack = STARTUP.parent / "hold_ack"
        sgdc = ("current_design ack_probe\nclock -name main_clk -period 1 -domain MAIN\n"
                "clock -name io_clk -period 4 -domain IO\nreset -name rst_n -value 0 -async\n")
        with (ack / "expected.csv").open() as file:
            cases = list(csv.DictReader(file))
        for case in cases:
            for diagnostic in (False, True):
                with self.subTest(case=case["id"], diagnostic=diagnostic):
                    args = ["--data-hold-direct", "ack_probe.first_q"] if diagnostic else []
                    _, (row,) = self.crossings("ack_probe", *args, "-G", "HEALTHY=" + case["healthy"],
                                               "-G", "COMPLETE=" + case["complete"],
                                               "-G", "INIT=4'b" + case["init"], rtl=[ack / "ack.sv"], sgdc=sgdc)
                    self.assertEqual(row["category"], "CAUTION")
                    self.assertEqual(row["rule"], "Ac_cdc04")
                    self.assertTrue(row.get("direct_capture"))
                    if case["source_retained"] == "1":
                        self.assertEqual(row.get("hold_check", {}).get("status"), "proven")
                        self.assertTrue(row["hold_check"].get("reset_invariant"))
                    elif diagnostic:
                        self.assertEqual(row["hold_check"]["status"], "violated")
                    else:
                        self.assertNotIn("hold_check", row)

    def test_reset_to_one_does_not_accept_an_inverted_or_unrelated_input(self):
        source = """
module async_load(input logic a, b, rst_n, allow, d, output logic dest);
    logic src;
    always_ff @(posedge a) src <= d;
    always_ff @(posedge b RESET) BODY
endmodule
"""
        for expr, direct in (("src", True), ("~src", False), ("src | allow", False), ("allow & src", False)):
            for asynchronous in (True, False):
                with self.subTest(assignment=expr, asynchronous=asynchronous), tempfile.TemporaryDirectory() as tmp:
                    rtl = Path(tmp, "async_load.sv")
                    event = "or negedge rst_n" if asynchronous else ""
                    body = f"if (!rst_n) dest <= 1; else dest <= {expr};"
                    rtl.write_text(source.replace("RESET", event).replace("BODY", body))
                    _, rows = self.crossings("async_load", rtl=[rtl])
                    row, = (r for r in rows if r["source"] == "async_load.src" and r["dest"] == "async_load.dest")
                    self.assertEqual(row.get("direct_capture", False), direct and asynchronous)

    def test_direct_capture_requires_all_readers_to_copy(self):
        # A PLIC-style receiver clocks the entire interrupt vector. A
        # second, enabled use of one lane still needs the temporal search.
        source = """
module gateway(input logic a, b, ra_n, rb_n, gate, d, en,
               output logic [129:0] data_b);
    logic data_a;
    always_ff @(posedge a or negedge ra_n)
        if (!ra_n) data_a <= 0;
        else data_a <= d;
    wire reset_n = rb_n && gate;
    always_ff @(posedge b or negedge reset_n)
        if (!reset_n) data_b <= '0;
        else begin
            data_b[128:0] <= {data_a, 128'd0};
            SECOND
        end
endmodule
"""
        for second, direct in (("data_b[129] <= data_a;", True),
                               ("if (en) data_b[129] <= data_a;", False),
                               ("data_b[129] <= data_a & en;", False)):
            with self.subTest(second=second), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "gateway.sv")
                rtl.write_text(source.replace("SECOND", second))
                _, rows = self.crossings("gateway", rtl=[rtl])
                row, = (r for r in rows if r["dest"] == "gateway.data_b" and r["source"] == "gateway.data_a")
                self.assertEqual(row.get("direct_capture", False), direct, row)
                if direct:
                    self.assertNotIn("hold_check", row)
                    self.assertEqual(row["category"], "VIOLATION")

    def test_direct_and_conditional_readers_of_one_bit(self):
        text = """
module shared(input logic clk_a, clk_b, send, aux, d, output logic [1:0] data_b = 0);
    logic data_a = 0;
    always_ff @(posedge clk_a) if (send) data_a <= d;
    always_ff @(posedge clk_b) begin
        data_b[0] <= data_a;
        if (aux) data_b[1] <= data_a;
    end
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "shared.sv")
            rtl.write_text(text)
            _, (row,) = self.payload("shared", rtl=[rtl])
            hold = row["hold_check"]
            self.assertEqual(hold["status"], "violated", hold)
            self.assertIn("aux=1", hold["trace"][-1])

    def test_counterexample_names_the_active_conditional_reader(self):
        # The late 1 sets lane 1 in both modes 1 and 2. Only mode 1 copies
        # both possible source values independently of the previous FF state.
        rtl = HOLD.parents[2] / "bench/cdc_structural/counts/witness_lanes.sv"
        for mode in range(3):
            with self.subTest(mode=mode):
                _, (row,) = self.payload("witness_lanes", "-G", f"MODE={mode}", rtl=[rtl])
                check = row["hold_check"]
                self.assertEqual(check["status"], "violated")
                self.assertEqual(len(check["trace"]), 2)
                self.assertIn("aux=1", check["trace"][-1])
                self.assertIs(check["capture_window"].get("control_only", False), mode == 2)
                if mode == 1:
                    self.assertIn("data_b captures data_a", check["trace"][-1])
                    self.assertIn("data_b captures it", check["reason"])
                else:
                    for line in (check["trace"][-1], check["reason"]):
                        source = "control signal data_a" if mode == 2 else "data_a"
                        self.assertIn("next value of data_b[1] depends on " + source, line)
                        self.assertNotIn("captures", line)

    def test_conditional_proof_does_not_clear_a_direct_lane(self):
        text = (HOLD / "mixed_fanout.sv").read_text().replace("r2, r1, r1, req_a", "r2, r1, r2, req_a")
        text = text.replace("if (r2 && !seen) data_b[0]", "data_b[0]").replace("if (aux && a2) data_a[1] <= d;", "")
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "direct.sv")
            rtl.write_text(text)
            _, rows = self.crossings("mixed_fanout", rtl=[rtl])
            row, = (c for c in rows if c["dest"].endswith(".data_b") and c["rule"] != "Ac_cdc12")
            self.assertEqual((row["category"], row["rule"]), ("VIOLATION", "Ac_cdc01"))
            self.assertNotIn("hold_check", row)

    def test_fanout_sensitivity_depends_on_capture(self):
        # Delaying a falling sample can extend a level. It cannot create
        # another rising edge when the previous level is remembered.
        original = RTL[0].read_text().split("endmodule", 1)[0] + "endmodule"
        text = original.replace("ack_b <= r2;", "ack_b <= r1; r3 <= r2; r4 <= r3;")
        text = text.replace("r1, r2,", "r1, r2, r3, r4,").replace("r1 <= 1'b0;", "r1 <= 0; r3 <= 0; r4 <= 0;")
        for enable, sensitive in (("r2 && !r3", False), ("r3 && !r4", True)):
            with self.subTest(enable=enable), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "edge.sv")
                rtl.write_text(text.replace("if (r2)", f"if ({enable})"))
                _, (row,) = self.payload("held_4phase", rtl=[rtl])
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "unproven")
                self.assertIn("sample r1 on the same clock edge", hold["reason"])
                self.assertEqual("fanout_check" in hold, sensitive)
                if sensitive:
                    self.assertIs(hold["fanout_check"]["old_value"], False)

    def test_dependent_change_stays_local_to_its_reader(self):
        for top, source, dest in (
            ("open_kept_stage", "u_tx.req_q", "r1"),
            ("open_foreign_gate", "open_a", "u_rx.u_sync.q"),
        ):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "unproven")
                self.assertFalse(hold["trace"])
                self.assertEqual(hold["dependency_check"], {
                    "source": f"{top}.{source}", "source_select": "",
                    "dest": f"{top}.{dest}", "dest_select": "",
                })
        for top in ("open_mode_strap", "open_joined_request"):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                self.assertNotIn("dependency_check", row["hold_check"])

    def divider_steps(self, *args, domain="PARENT"):
        sgdc = f"""current_design divider_steps
clock -name s -domain DATA -period 10 -edge {{0 5}}
clock -name p -domain {domain} -period 10 -edge {{0 5}}
reset -name rst_n -value 0 -async
set_case_analysis -name enable -value 1
"""
        _, rows = self.crossings("divider_steps", "--data-hold-vcd", "waves", *args,
                                 rtl=[HOLD / "divider_steps.sv"], sgdc=sgdc)
        hold, = [row["hold_check"] for row in rows if row["rule"] == "Ac_cdc04"
                 and row["dest"] == "divider_steps.stage1"]
        return hold

    def test_divider_replay_honours_sgdc_roots_behind_a_gate(self):
        for extra in ((), ("-D", "BYPASS")):
            with self.subTest(extra=extra):
                hold = self.divider_steps(*extra, domain="DATA")
                self.assertEqual(hold["status"], "unproven")
                self.assertFalse(hold["trace"])
                self.assertNotIn("vcd", hold)
                self.assertNotIn("divider_replay", hold)
                stop = hold["clock_replay"]
                if extra:
                    self.assertEqual(stop["kind"], "related_clocks")
                else:
                    self.assertEqual(stop["blocker"], "related_parent")
                    self.assertIn("divider_steps.s", hold["reason"])
                    self.assertIn("divider_steps.p", hold["reason"])
                self.assertEqual(self.divider_steps(*extra)["status"], "violated")

    def divider_cycle(self, case, depth=10, *, rtl=None):
        path = Path(circuits.__file__).parent / "cycle"
        top = "cycle_driver"
        with tempfile.TemporaryDirectory() as tmp:
            wave = Path(tmp) / "waves"
            source = path / "cycle.sv"
            if rtl is not None:
                source = Path(tmp) / "custom.sv"
                source.write_text(rtl)
            _, rows = self.crossings(top, "--sgdc", path / "mode.sgdc", "-D", case,
                                     "--data-hold-direct", top + ".stage1", "--data-hold-vcd", wave,
                                     "--data-hold-depth", str(depth), rtl=[source])
            row, = [r for r in rows if r["source"] == top + ".payload" and r["dest"] == top + ".stage1"]
            hold = row["hold_check"]
            if hold["status"] == "unproven":
                self.assertEqual(hold["trace"], [])
                self.assertNotIn("vcd", hold)
                self.assertNotIn("divider_replay", hold)
                self.assertFalse(list(wave.glob("*.vcd")))
            return hold

    def test_divider_cycle_explains_the_missing_edge_only_after_a_complete_repeat(self):
        for case, start, step in [("CYCLE", 0, 2), ("PREFIX", 1, 2), ("ONCE", 1, 3)]:
            for depth in (start + 3, 10):
                with self.subTest(case=case, depth=depth):
                    hold = self.divider_cycle(case, depth)
                    self.assertEqual(hold["status"], "unproven")
                    stop = hold["clock_replay"]
                    self.assertEqual(stop["blocker"], "cycle_without_edge")
                    self.assertEqual((stop["failed_step"], stop["parent_edges"]), (step, start + 3))
                    self.assertEqual(stop["cycle"], {"start": start, "period": 3, "state_bits": 4,
                                                     "reset": "cycle_driver.rst_n", "reset_active": 0})
                    self.assertIn("3 parent edges", hold["reason"])
                    self.assertNotIn("--data-hold-depth", hold["reason"])
                    phase = [pin for pin in stop["driver_inputs"] if pin.get("register") == "cycle_driver.phase"]
                    self.assertEqual({pin["signal"] for pin in phase}, {f"cycle_driver.phase[{i}]" for i in range(3)})

    def test_divider_cycle_preserves_late_real_edges_reset_reassertion_and_short_depth(self):
        late = self.divider_cycle("LATE")
        self.assertEqual(late["status"], "violated")
        self.assertEqual(late["divider_replay"]["ticks"], [{"step": 2, "parent_edges": 3}])
        for case, depth, blocker in [("REASSERT", 10, "control_reasserted"), ("PREFIX", 3, "parent_depth")]:
            with self.subTest(case=case):
                hold = self.divider_cycle(case, depth)
                self.assertEqual(hold["status"], "unproven")
                self.assertEqual(hold["clock_replay"]["blocker"], blocker)
                self.assertNotIn("cycle", hold["clock_replay"])

    def test_divider_cycle_uses_the_requested_negative_edge(self):
        base = (Path(circuits.__file__).parent / "cycle/cycle.sv").read_text()
        rtl = base.replace("posedge div", "negedge div").replace("div <= 0;", "div <= 1;")
        late = self.divider_cycle("LATE", rtl=rtl)
        self.assertEqual(late["status"], "violated")
        self.assertEqual(late["divider_replay"]["generated_event"], "negedge")
        hold = self.divider_cycle("CYCLE", rtl=rtl)
        self.assertEqual(hold["status"], "unproven")
        self.assertEqual(hold["clock_replay"]["cycle"]["period"], 3)
        self.assertIn("negedge", hold["reason"])

    def test_divider_replay_carries_state_between_requested_ticks(self):
        hold = self.divider_steps("--data-hold-depth", "5")
        self.assertEqual(hold["status"], "violated")
        self.assertEqual(hold["divider_replay"]["ticks"], [
            {"step": 1, "parent_edges": 1}, {"step": 2, "parent_edges": 2},
            {"step": 4, "parent_edges": 2}])
        for extra, blocker, step, count in [
                (("--data-hold-depth", "4"), "parent_depth", 4, 4),
                (("-D", "STUCK"), "stationary_driver", 2, 2)]:
            with self.subTest(blocker=blocker):
                hold = self.divider_steps(*extra)
                self.assertEqual(hold["status"], "unproven")
                self.assertFalse(hold["trace"])
                self.assertNotIn("vcd", hold)
                self.assertNotIn("divider_replay", hold)
                stop = hold["clock_replay"]
                self.assertEqual((stop["blocker"], stop["failed_step"], stop["parent_edges"]),
                                 (blocker, step, count))
                if blocker == "parent_depth":
                    self.assertIn("--data-hold-depth", hold["reason"])

    def test_divider_replay_requires_real_edges_in_the_original_clock_cone(self):
        for top in circuits.CASES:
            with self.subTest(top=top), tempfile.TemporaryDirectory() as tmp:
                path = circuits.emit(Path(tmp), top)
                _, rows = self.crossings(top, "--sgdc", path / "mode.sgdc", "--data-hold-direct", top + ".stage1",
                                         "--data-hold-vcd", tmp, rtl=[path / "top.sv"])
                hold, = [r["hold_check"] for r in rows if (r["source"], r["dest"]) ==
                         (top + ".payload", top + ".stage1") and r["rule"] == "Ac_cdc04"]
                if top not in ("direct_toggle", "one_shot_fall"):
                    self.assertEqual(hold["status"], "unproven")
                    self.assertNotIn("divider_replay", hold)
                    self.assertNotIn("vcd", hold)
                    self.assertFalse(hold["trace"])
                    continue
                self.assertEqual(hold["status"], "violated")
                self.assertNotIn("clock_replay", hold)
                replay = hold["divider_replay"]
                self.assertEqual(replay["generated_clock"], top + ".div")
                self.assertEqual(replay["generated_event"], circuits.CASES[top].event)
                self.assertEqual((replay["parent_clock"], replay["parent_event"]), (top + ".p", "posedge"))
                self.assertEqual((replay["reset"], replay["reset_active"]), (top + ".rst_n", 0))
                self.assertEqual(replay["side"], "destination")
                self.assertEqual(replay["ticks"], [{"step": len(hold["trace"]), "parent_edges": 1}])
                self.assertIn("parent_edges", Path(hold["vcd"]).read_text())
                index = (Path(tmp) / "hold-index.md").read_text()
                self.assertIn("Parent clock", index)
                self.assertIn(f"posedge {top}.p", index)
                self.assertIn(circuits.CASES[top].event + " " + top + ".div", index)
                self.assertIn(f"Step {len(hold['trace'])}", index)
                self.assertIn("parent_edges", index)

    def test_divider_replay_counts_parent_edges_behind_usb_gates(self):
        clocks = (STARTUP / "clocks.sgdc").read_text().replace("usb_startup", "usb_divider")
        clocks = clocks.replace("41.666666", "10.416666")
        rtl = [STARTUP / "usb_startup.sv", STARTUP.parent / "hold_usb_divider/usb_divider.sv"]
        for gates in range(3):
            args = ["-D", "DIRECT", "-D", f"GATES={gates}"]
            if not gates:
                args += ["--data-hold-direct", "usb_divider.u.stage1"]
            with self.subTest(gates=gates):
                _, rows = self.crossings("usb_divider", *args, rtl=rtl, sgdc=clocks)
                hold, = [r["hold_check"] for r in rows
                         if r["dest"] == "usb_divider.u.stage1" and r["rule"] == "Ac_cdc04"]
                self.assertEqual(hold["status"], "violated")
                replay = hold["divider_replay"]
                self.assertEqual((replay["state_bits"], replay["folded_gates"]), (3, gates))
                self.assertEqual(replay["ticks"], [{"step": 10, "parent_edges": 2}])
                self.assertNotIn("vcd", hold)

    def test_divider_replay_follows_the_parent_polarity_on_an_unconditional_toggle(self):
        _, (row,) = self.crossings("clock_driver", "-D", "RUNNING", rtl=[HOLD / "clock_driver.sv"])
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "violated")
        replay = hold["divider_replay"]
        self.assertEqual(replay["parent_event"], "negedge")
        self.assertEqual(replay["generated_clock"], "clock_driver.div_q[3]")
        self.assertEqual(replay["folded_gates"], 2)

    def release_case(self, *args, rtl=None, mode: int | None = 0, active=0, aux="AUX", two=True):
        pin = "rst" if active else "rst_n"
        sgdc = f"""current_design clock_controls
clock -name s -domain DATA -period 10
clock -name p -domain PARENT -period 10
clock -name aux -domain {aux} -period 10
reset -name {pin} -value {active} -async
"""
        if mode is not None:
            sgdc += f"set_case_analysis -name mode -value {mode}\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = HOLD / "clock_controls.sv"
            if rtl is not None:
                path = Path(tmp) / "controls.sv"
                path.write_text(rtl)
            options = ("-D", "TWO") if two else ()
            _, rows = self.crossings("clock_controls", *options, *args,
                                     "--data-hold-direct", "clock_controls.stage1",
                                     "--data-hold-vcd", tmp, rtl=[path], sgdc=sgdc)
            hold, = [r["hold_check"] for r in rows if r["rule"] == "Ac_cdc04"
                     and r["source"] == "clock_controls.payload"]
            if "vcd" in hold:
                hold["wave"] = Path(hold["vcd"]).read_text()
            return hold

    def test_divider_release_uses_old_synchronous_state_and_both_reset_polarities(self):
        base = (HOLD / "clock_controls.sv").read_text()
        for active in (0, 1):
            rtl = base
            if active:
                rtl = rtl.replace("!rst_n", "rst").replace("negedge rst_n", "posedge rst").replace("rst_n", "rst")
                rtl = rtl.replace("sync1 <= 1;", "sync1 <= 0;")
                rtl = rtl.replace("sync1 <= 0; sync2 <= 0;", "sync1 <= 1; sync2 <= 1;")
                rtl = rtl.replace("negedge sync2", "posedge sync2").replace("!sync2", "sync2")
            with self.subTest(active=active):
                hold = self.release_case(rtl=rtl, active=active)
                self.assertEqual(hold["status"], "violated")
                replay = hold["divider_replay"]
                self.assertEqual(replay["reset_active"], active)
                self.assertEqual(replay["state_bits"], 5)
                self.assertEqual(replay["release"], {"register": "clock_controls.sync2", "active": active,
                                                     "parent_edge": 2})
                self.assertEqual(replay["ticks"], [{"step": 2, "parent_edges": 3}])
                self.assertIn("clock_controls.sync2", hold["wave"])
                self.assertIn("b00000000000000000000000000000011 c", hold["wave"])

    def test_divider_release_rejects_a_missing_or_reasserted_reset_and_a_short_budget(self):
        base = (HOLD / "clock_controls.sv").read_text()
        for value, blocker in (("0", "stationary_driver"), ("~sync1", "control_reasserted")):
            with self.subTest(value=value):
                hold = self.release_case(rtl=base.replace("sync1 <= 1;", f"sync1 <= {value};"))
                self.assertEqual(hold["status"], "unproven")
                self.assertEqual(hold["clock_replay"]["blocker"], blocker)
                self.assertFalse(hold["trace"])
                self.assertNotIn("vcd", hold)
        short = self.release_case("--data-hold-depth", "2")
        self.assertEqual(short["status"], "unproven")
        self.assertEqual(short["clock_replay"]["blocker"], "parent_depth")
        free = self.release_case(mode=None)
        self.assertEqual(free["status"], "unproven")
        self.assertEqual(free["clock_replay"]["blocker"], "driver_input")
        self.assertIn("clock_controls.mode", free["reason"])
        combined = base.replace("negedge sync2", "negedge (sync2 & rst_n)").replace("!sync2", "!(sync2 & rst_n)")
        self.assertEqual(self.release_case(rtl=combined)["clock_replay"]["blocker"], "internal_control")

    def test_divider_release_precedes_only_the_first_tick_and_respects_the_input_mode(self):
        base = (HOLD / "clock_controls.sv").read_text()
        rtl = base.replace("logic [1:0] payload, stage1;", """logic [1:0] armed;
    always_ff @(posedge div or negedge rst_n)
        if (!rst_n) armed <= 0;
        else armed <= armed + 1'b1;
    logic [1:0] payload, stage1;""").replace("begin stage1 <= payload;", "begin if (armed == 2) stage1 <= payload;")
        replay = self.release_case(rtl=rtl)["divider_replay"]
        self.assertEqual([t["parent_edges"] for t in replay["ticks"]], [3, 2, 2])
        stalled = self.release_case(rtl=rtl, mode=1)
        self.assertEqual(stalled["status"], "unproven")
        self.assertEqual(stalled["clock_replay"]["blocker"], "stationary_driver")
        self.assertNotIn("vcd", stalled)

    def test_divider_release_can_pause_for_independent_auxiliary_edges(self):
        hold = self.release_case(two=False)
        self.assertEqual(hold["status"], "violated")
        self.assertEqual(hold["divider_replay"]["ticks"], [{"step": 3, "parent_edges": 3}])
        self.assertIn("aux", hold["trace"][0])
        self.assertIn("ready", hold["trace"][0])
        self.assertIn("payload", hold["trace"][1])
        self.assertIn("stage1", hold["trace"][2])

    def test_divider_release_keeps_the_parent_separate_from_every_auxiliary_edge(self):
        rtl = (HOLD / "clock_controls.sv").read_text()
        for aux, source, cause in (("PARENT", rtl, "related_parent"),
                                   ("AUX", rtl.replace("negedge aux", "negedge p"), "related_parent"),
                                   ("DATA", rtl, "related_clocks")):
            with self.subTest(aux=aux):
                hold = self.release_case(rtl=source, two=False, aux=aux)
                self.assertEqual(hold["status"], "unproven")
                stop = hold["clock_replay"]
                self.assertEqual(stop.get("blocker", stop["kind"]), cause)
                self.assertNotIn("divider_replay", hold)
                self.assertFalse(hold["trace"])
                self.assertNotIn("vcd", hold)

    def test_clock_replay_traces_the_actual_parent_async_control_and_extra_clocks(self):
        for defs in ((), ("-D", "TWO"), ("-D", "WIDE")):
            with self.subTest(defs=defs):
                _, rows = self.crossings("clock_controls", *defs, "--data-hold-direct", "clock_controls.stage1",
                                         "--data-hold-vcd", "waves", rtl=[HOLD / "clock_controls.sv"])
                hold, = [r["hold_check"] for r in rows if r["rule"] == "Ac_cdc04"]
                self.assertEqual(hold["status"], "unproven")
                self.assertFalse(hold["trace"])
                self.assertNotIn("vcd", hold)
                stop = hold["clock_replay"]
                self.assertEqual(stop["blocker"], "driver_input")
                self.assertIn("clock_controls.mode", hold["reason"])
                pins = stop["driver_inputs"]
                self.assertEqual(len({pin["signal"] for pin in pins}), len(pins))
                by_name = {pin["signal"]: pin for pin in pins}
                self.assertEqual(by_name["clock_controls.p"]["role"], "parent_clock")
                self.assertEqual(by_name["clock_controls.p"]["event"], "posedge")
                reset = by_name["clock_controls.sync2"]
                self.assertEqual((reset["role"], reset["register"], reset["clock"], reset["event"]),
                                 ("async_control", "clock_controls.sync2", "clock_controls.p", "posedge"))
                self.assertNotIn("clock_controls.div", by_name)
                if "TWO" in defs:
                    self.assertNotIn("clock_controls.aux", by_name)
                else:
                    aux = by_name["clock_controls.aux"]
                    self.assertEqual((aux["role"], aux["event"]), ("other_clock", "negedge"))
                    self.assertIn("clock_controls.aux", hold["reason"])
                if "WIDE" in defs:
                    self.assertTrue(stop["driver_inputs_incomplete"])
                    self.assertEqual(len(pins), 16)
                else:
                    self.assertNotIn("driver_inputs_incomplete", stop)
                    mode = [p for p in pins if p["role"] == "next_state"]
                    self.assertEqual({p["signal"] for p in mode},
                                     {"clock_controls.config_q[0]", "clock_controls.config_q[1]"})
                    self.assertEqual({p["register"] for p in mode}, {"clock_controls.config_q"})

    def test_clock_replay_distinguishes_a_register_clock_from_its_parent(self):
        _, (row,) = self.crossings("clock_driver", "--data-hold-vcd", "waves", rtl=[HOLD / "clock_driver.sv"])
        hold = row["hold_check"]
        self.assertEqual((row["category"], hold["status"]), ("CAUTION", "unproven"))
        self.assertFalse(hold["trace"])
        self.assertNotIn("vcd", hold)
        stop = hold["clock_replay"]
        self.assertEqual(stop["kind"], "internal_clock")
        self.assertEqual((stop["clock"], stop["event"], stop["edge"]),
                         ("clock_driver.leaf", "posedge", "div_q[3] rising"))
        self.assertEqual(stop["driver_register"], "clock_driver.div_q[3]")
        self.assertEqual(stop["blocker"], "driver_input")
        self.assertIn({"signal": "clock_driver.run", "role": "next_state"}, stop["driver_inputs"])
        self.assertEqual((stop["driver_clock"], stop["driver_event"]), ("clock_driver.b", "negedge"))
        self.assertEqual(stop["folded_gates"], 2)
        self.assertIn(stop["driver_register"], hold["reason"])
        self.assertIn("negedge clock_driver.b", hold["reason"])
        for top in ("open_high_latch", "open_half_cycle"):
            _, (other,) = self.payload(top)
            self.assertNotIn("driver_register", other["hold_check"]["clock_replay"])

    def test_opposite_edge_selector_replays_both_edge_polarities_after_priming(self):
        for case in opposite_edges.cases():
            for options in ((), ("--extended-checks", "--network-json")):
                with self.subTest(case=case.name, options=options), tempfile.TemporaryDirectory() as tmp:
                    source = Path(tmp, "top.sv")
                    source.write_text(case.rtl)
                    kwargs = {"sgdc": case.sgdc} if case.sgdc else {}
                    _, rows = self.crossings(case.top, *options, "--data-hold-vcd", tmp, rtl=[source], **kwargs)
                    row, = (r for r in rows if (r["source"], r["dest"]) == (case.source, case.dest))
                    check = row["hold_check"]
                    if not case.late:
                        self.assertEqual(check["status"], "unproven")
                        self.assertEqual(check["clock_replay"]["kind"], "related_clocks")
                        self.assertFalse(check["trace"])
                        self.assertNotIn("vcd", check)
                        continue
                    self.assertEqual(check["status"], "violated")
                    self.assertNotIn("clock_replay", check)
                    window = check["capture_window"]
                    self.assertEqual([window[k] for k in ("previous_clock_step", "change_step", "capture_step")],
                                     [3, 5, 6])
                    self.assertEqual(len(check["trace"]), 6)
                    self.assertEqual(check["vcd_change_step"], 5)
                    self.assertEqual(check["vcd_capture_step"], 6)
                    self.assertTrue(any("alternate" in a for a in check["assumptions"]))
                    for i, line in enumerate(check["trace"]):
                        if i in (0, 4):
                            self.assertTrue(line.startswith("src_clk edge"), line)
                        else:
                            self.assertTrue(line.startswith("dst_clk"), line)
                            self.assertEqual("falling" in line, (i in (1, 3)) != (case.name == "reverse"))
                    trace = Path(check["vcd"]).read_text()
                    self.assertIn("dest_opposite_edge", trace)
                    # The recorded priming edges must actually drive both pins before the first capture.
                    priming = trace.partition("#30\n")[0]
                    self.assertCountEqual(re.findall(r"^0(p\d+)$", priming, re.MULTILINE), ["p0", "p1"])
                    self.assertNotRegex(trace.split("#10\n", 1)[1], r"\nxp[01]\n")
                    self.assertEqual(re.findall(r"^#(\d+)\n(?:[^#]*?\n)?1e6$", trace, re.MULTILINE), ["20", "40"])

    def test_opposite_edge_replay_needs_the_whole_schedule_and_direct_input_pins(self):
        case = opposite_edges.Sample("selector")
        for before, after, args in (
            ("", "", ("--data-hold-depth", "5")),
            ("sel <= sel_i", "sel <= 1'b1", ()),
            ("src <= src_i", "src <= 1'b1", ()),
            ("negedge dst_clk", "negedge generated", ()),
            ("sel <= sel_i", "sel <= ~sel", ()),
        ):
            with self.subTest(change=after, args=args), tempfile.TemporaryDirectory() as tmp:
                text = case.rtl.replace(before, after)
                if "generated" in after:
                    text = text.replace("logic sel;", "logic sel; wire generated = dst_clk;")
                source = Path(tmp, "top.sv")
                source.write_text(text)
                _, rows = self.crossings(case.top, *args, "--data-hold-vcd", tmp, rtl=[source])
                goal, = (r["hold_check"] for r in rows if r["source"] == case.source and r["rule"] == "Ac_cdc01")
                self.assertNotEqual(goal["status"], "violated")
                self.assertNotIn("vcd", goal)

    def test_clock_replay_identifies_a_blocked_candidate_without_a_waveform(self):
        for top, kind, pin, user in (
                ("open_high_latch", "internal_clock", "clk_g", "data_a"),
                ("open_half_cycle", "related_clocks", "clk_n", "ack_n")):
            with self.subTest(top=top):
                _, (row,) = self.payload(top, "--data-hold-vcd", "waves")
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "unproven")
                self.assertFalse(hold["trace"])
                for field in ("vcd", "capture_window", "step_limit", "resource_limit"):
                    self.assertNotIn(field, hold)
                stop = hold["clock_replay"]
                self.assertEqual(stop["kind"], kind)
                self.assertEqual(stop["register"], f"{top}.{user}")
                self.assertEqual(stop["clock"], f"{top}.{pin}")
                self.assertEqual(stop["event"], "posedge")
                self.assertGreater(stop["candidate_rounds"], 0)
                self.assertIn(pin, hold["reason"])
                if kind == "related_clocks":
                    self.assertEqual(stop["edge"], "clk_b falling")
                    self.assertEqual(stop["related_edge"], "clk_b rising")
                    self.assertEqual(stop["related_event"], "posedge")
                    self.assertEqual(stop["related_clock"], f"{top}.clk_b")
                    self.assertEqual(stop["related_register"], f"{top}.data_b")
                else:
                    self.assertNotIn("related_clock", stop)
        _, (row,) = self.payload("open_reset_edge")
        stop = row["hold_check"]["clock_replay"]
        self.assertEqual((stop["clock"], stop["event"], stop["edge"]),
                         ("open_reset_edge.clk_a", "negedge", "clk_a falling"))
        self.assertEqual((stop["related_clock"], stop["related_event"], stop["related_edge"]),
                         ("open_reset_edge.clk_a", "posedge", "clk_a rising"))
        for top in ("open_latch", "open_still_divider", "run_counter"):
            _, (row,) = self.payload(top)
            self.assertNotIn("clock_replay", row["hold_check"])

    def test_undecided_payload_is_not_clean(self):
        reasons = {
            "open_one_stage": "fewer than the required 2",
            "open_primitive": "without a modelled driver (parity)",
            "open_latch": "not modelled",
            "open_break": "through an unsupported statement",
            "open_word_break": "word is not a register that is modelled",
            "open_wide": "too wide",
            "open_foreign_gate": "The clock gate of u_rx.u_sync.q reads open_a of another clock without a synchronizer",
            "open_high_latch": "generated or gated",
            "open_closed_gate": "start value of ack and full",
            "open_still_divider": "start value of ack",
            "open_paused_divider": "start value of ack",
            "open_gate_of_two": "start value of ack",
            "open_dead_clock": "u_tx.data_a[0] reads again, which can change between two clock edges, through logic",
            "open_select_gate": "start value of ack",
            "open_rare_load": "start value of data_a",
            "open_unused": "No capture",
            "open_early_compare": "r1 is used after 1 synchronizer stage, fewer than the required 2",
            "open_kept_stage": "r1 reads u_tx.req_q of another clock through logic",
            "open_free_stage": "r1 can keep a value of another clock while r2 reads it",
            "open_stage_gate": "r1 is used after 1 synchronizer stage, fewer than the required 2",
            "open_gated_flip": "The clock gate of flip reads wake of another clock without a synchronizer",
            "open_split_state": "Asynchronous controls depend on each other",
            "open_clear_both": "how long u_rx.data_b[0] can read the old value of",
            "open_brief_pin": "how long data_b[0] can read the old value of stop",
            "open_late_change": "how long data_b[0] can read the old value of live",
            "open_cleared_at_once": "how long on2 can read the old value of on",
            "open_sampled_at_once": "how long data_b[0] can read the old value of r2",
            "open_missed_clear": "a pulse that armed misses",
            "open_missed_pulse": "a pulse of aux that u_seen.m samples and that live misses",
            "open_pin_stops": "how long data_a[0] can read the old value of stop",
            "open_trigger": "u.ready, which can change between two clock edges, through logic",
            "open_struct_logic": "depends on a function call",
            "open_overtaken": "how long u_first.m can read the old value of first",
            "open_lock": "how long a1 can read the old value of busy",
            "open_initial_value": "start value of live",
            "open_request_start": "start value of req_a",
            "open_blocked_reset": "start value of u_tx.req_q",
            "open_stopped_clock": "start value of a2",
            "open_strapped": "never changes after the start.",
            "open_pin_loads": "data_a never changes after the start. The search assumes that aux, which is not named "
                              "or declared as a reset, stays inactive.",
            "open_unknown_start": "start value of live, which no reset or initial value defines",
            "open_mode_strap": "reads mode of another clock through logic",
            "open_joined_request": "reads even of another clock through logic",
            "open_clear_gate": "Combinational logic drives the asynchronous control of req_a",
            "open_payload_clears": "reaches an asynchronous control",
            "open_short_pulse": "Asynchronous controls depend on each other",
            "open_half_cycle": "are unrelated, but they are not",
            "open_reset_edge": "are unrelated, but they are not",
            "open_clock_as_data": "a clock that is read as data (clk_b)",
            "open_wide_read": "data_b reads the payload through a function call",
            "open_sr_latch": "a combinational loop",
            "open_index": "an index out of range",
            "open_dont_care": "an x or z value",
            "open_black_box": "a module without a definition (refill)",
            "open_function_loop": "a function call",
            "open_function_result": "a function call",
            "open_carry": "data_b reads the payload through an unsupported expression",
            "open_function_body": "reads the payload through a function call",
            "open_long_timeout": "too many clock edges",
            "open_long_delay": "more than 96 register bits",
            "open_follower": "data_b loads data_a without a clock edge",
            "open_lanes": "data_b reads the payload through an unsupported expression",
            "open_second_writer":
                "data_a is not a register that is modelled: a register that several always blocks write",
            "open_word_gate": "data_a is not a register that is modelled: a signal with several drivers",
            "open_inout": "data_b reads the payload through a signal without a modelled driver (u_rx.word)",
            "open_event": "busy has an event that is not a clock edge",
            "open_late_initial": "live has an initial value that comes after a delay",
        }
        # bench/cdc_structural/counts/hold_replay.sv checks these schedules on the RTL.
        counted = {"open_kind": "abbab", "open_nested_count": "abbbaaab"}
        self.assertEqual(sorted([*reasons, *counted, "open_start"]), sorted(tops("open")))
        for top, edges in counted.items():
            with self.subTest(top=top):
                code, (row,) = self.payload(top, "--strict")
                self.assertGreater(code, 0)
                hold = row["hold_check"]
                self.assertEqual((row["category"], row["rule"], hold["status"]),
                                 ("VIOLATION", "Ac_cdc01", "violated"))
                trace = hold["trace"]
                self.assertEqual([step.split()[0] for step in trace], [f"clk_{edge}" for edge in edges])
                self.assertIn("data_a[0]", trace[-2])
                self.assertIn("data_a[0]", trace[-1])
                self.assertIn("u_rx.data_b", trace[-1])
                if top == "open_nested_count":
                    for line in (trace[-1], hold["reason"]):
                        self.assertIn("next value of u_rx.data_b[0] depends on u_tx.data_a[0]", line)
                        self.assertNotIn("captures", line)
                else:
                    self.assertIn("u_rx.data_b captures data_a[0]", trace[-1])
                    self.assertIn("u_rx.data_b captures it", hold["reason"])
        code, (row,) = self.payload("open_start", "--strict")
        self.assertGreater(code, 0)
        hold = row["hold_check"]
        self.assertEqual(hold["status"], "conditional")
        self.assertIn("req_a=1", hold["initial_state_reachability"]["release_state"])
        self.assertIn("data_b[0] 0->1 (capture)", hold["trace"][-1])
        for top, reason in reasons.items():
            with self.subTest(top=top):
                code, rows = self.payload(top, "--strict", "--ignore-unknown-modules")
                self.assertGreater(code, 0)
                self.assertEqual(len(rows), 2 if top in ("open_lanes", "open_second_writer") else 1)
                for row in rows:
                    self.assertEqual(row["hold_check"]["status"], "unproven")
                    self.assertIn(reason, row["hold_check"]["reason"])
                    # In open_unused an idle handshake masks a live data input.
                    self.assertNotIn("settled_data_independent", row["hold_check"])
                    self.assertNotIn("arrival skew", row["recommendation"])

    def test_net_that_a_port_drives_too(self):
        # An assignment beside the port does not tell what the net carries. x[0] is not in the port.
        sender = "logic data_a, data_b; always_ff @(posedge clk_a) data_a <= d;"
        receiver = "always_ff @(posedge clk_b) if (d) data_b <= {}; assign q = data_b;"
        for port, declared, driven, net in (
            ("input wire x", "", "x = data_a", "x"),
            ("input wire x", "", "x = d ? data_a : 1'bz", "x"),
            ("input .hi(x[1])", "wire [1:0] x;", "x[1] = data_a", "x[1]"),
            ("input .hi(x[1])", "wire [1:0] x;", "x[0] = data_a", "x[0]"),
            ("input .hi(x[1])", "wire [1:0] x;", "x[1] = 1'bz", ""),
            ("input .hi({x[1], y})", "wire [1:0] x; wire y;", "y = 1'bz", ""),
            ("input wire x", "", "x = 1'bz", ""),
            ("inout wire x", "", "x = 1'bz", ""),
        ):
            with self.subTest(port=port, driven=driven), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "top.sv")
                if net:
                    rtl.write_text(f"""
module top (input logic clk_a, clk_b, d, {port}, output logic q);
    {declared} {sender} assign {driven}; {receiver.format(net)}
endmodule
""")
                else:
                    rtl.write_text(f"""
module rx (input logic clk_b, d, {port}, output logic q);
    {declared} logic data_b; assign {driven}; {receiver.format(driven.split()[0])}
endmodule
module top (input logic clk_a, clk_b, d, output logic q);
    {sender} wire [{int("{" in port)}:0] net; assign net = data_a; rx u (clk_b, d, net, q);
endmodule
""")
                code, (row,) = self.payload("top", rtl=[rtl])
                self.assertEqual((code, row["category"], row["hold_check"]["status"]),
                                 (1, "VIOLATION", "violated" if net == "x[0]" else "unproven"))

    def test_net_that_one_statement_drives_twice(self):
        # v carries both bits of the word, and only the upper one waits for the acknowledge.
        for ports, body, value in (
            ("input .w({v, v})", "wand v;", "v"),
            ("input .w({x[1:0], x[2:1]})", "wand [2:0] x;", "x[1]"),
            ("input .w({x[2:1], x[1:0]})", "wand [2:0] x;", "x[1]"),
            ("input logic [1:0] w", "wand v; assign {v, v} = w;", "v"),
            ("input logic [1:0] w", "wand v; two u (.a(w), .y({v, v}));", "v"),
            ("input logic [1:0] w", "logic v; always_comb {v, v} = w;", "v"),
            ("input logic [1:0] w", "logic v; always_comb begin logic x; {x, x} = w; v = x; end", "v"),
            ("input logic [1:0] w", "logic [2:0] v; always_comb {v[2:1], v[1:0]} = {w, w};", "v[1]"),
            ("input logic [1:0] w", "", "w"),
            # Each bit once.
            ("input .w({x[0], x[1]})", "wire [1:0] x;", "x[0]"),
            ("input logic [1:0] w", "wire [1:0] x; assign {x[0], x[1]} = w;", "x[0]"),
            ("input logic [1:0] w", "wire [1:0] x; two u (.a(w), .y({x[0], x[1]}));", "x[0]"),
            ("input logic [1:0] w", "logic [1:0] x; always_comb {x[0], x[1]} = w;", "x[0]"),
            ("input logic [1:0] w", "logic [1:0] x; always_comb for (int i = 0; i < 2; i++) {x[i]} = w[1 - i];", "x[0]"),
        ):
            with self.subTest(ports=ports, body=body), tempfile.TemporaryDirectory() as tmp:
                rtl = Path(tmp, "top.sv")
                target = "{data_b, data_b}" if value == "w" else "data_b"
                word = ("{data_a, 2'b11, data_h}" if "x[1:0], x[2:1]" in ports else
                        "{1'b1, data_a, data_h, 1'b1}" if "x[2:1], x[1:0]" in ports else "{data_a, data_h}")
                rtl.write_text(f"""
module two (input logic [1:0] a, output logic [1:0] y); assign y = a; endmodule
module rx (input logic clk, take, {ports}, output logic q);
    {body} logic data_b; always_ff @(posedge clk) if (take) {target} <= {value}; assign q = data_b;
endmodule
module top (input logic clk_a, clk_b, rst_n, send, d, e, output logic q);
    logic req, a1, a2, r1, r2, ack, data_a, data_h;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) {{req, a2, a1, data_a}} <= '0;
        else begin {{a2, a1}} <= {{a1, ack}}; if (send && req == a2) begin req <= ~req; data_a <= d; end end
    always_ff @(posedge clk_a) data_h <= e;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) {{ack, r2, r1}} <= '0; else {{ack, r2, r1}} <= {{r2, r1, req}};
    rx u_rx (.clk(clk_b), .take(r2 != ack), .w({word}), .q);
endmodule
""")
                code, rows = self.payload("top", rtl=[rtl])
                if value == "x[0]":
                    self.assertEqual((code, {r["hold_check"]["status"] for r in rows}), (0, {"proven"}))
                else:
                    self.assertGreater(code, 0)
                    (row,) = (r for r in rows if r["source"] == "top.data_h")
                    self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "unproven"))
                    self.assertIn("an unsupported assignment" if "always" in body or value == "w" else
                                  "a signal with several drivers", row["hold_check"]["reason"])

    def test_held_payload_with_an_unsettled_capture_is_a_violation(self):
        signals = {"raw_enable": "aux", "raw_pin": "ready", "raw_reset_pin": "ready", "raw_trigger": "u.ready",
                   "raw_request": "req", "raw_clock_gate": "open_a", "raw_gate_pin": "open_b",
                   "raw_two_gates": "aux", "raw_mode": "mode_a",
                   "raw_sampled_enable": "en_b", "raw_sampled_reset": "en_b", "raw_sampled_clear": "en_b",
                   "raw_falling_enable": "en_b", "raw_unlisted_enable": "en_b", "raw_cleared_enable": "en_b",
                   "raw_packed_enable": "data_b[8]", "raw_two_pins": "aux and d[0]",
                   "raw_open_gate": "aux", "raw_gate_chain": "aux",
                   "raw_foreign_mode": "mode_b", "raw_gated_mode": "mode_b", "raw_moving_mode": "mode_b",
                   "raw_function": "d",
                   "raw_inout": "a signal without a modelled driver (u_rx.word) and logic that is not modelled"}
        self.assertEqual(sorted((*signals, "raw_initial", "raw_reset_block")), sorted(tops("raw")))
        for top, signal in signals.items():
            with self.subTest(top=top):
                code, (row,) = self.payload(top)
                self.assertGreater(code, 0)
                self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "proven"))
                self.assertIn(f"depends on {signal}, which no synchronizer has settled", row["hold_check"]["reason"])
                if top == "raw_function":
                    self.assertEqual(row["hold_check"]["unsettled_inputs"], ["raw_function.d"])
                    self.assertEqual(row["hold_check"]["trace"], [])

    def test_request_of_a_third_clock_needs_every_stage(self):
        for stages, required, opaque, status in ((1, 2, 0, "unproven"), (2, 2, 0, "proven"), (2, 3, 0, "unproven"),
                                                 (3, 3, 0, "proven"), (1, 2, 1, "unproven"), (2, 2, 1, "proven")):
            with self.subTest(stages=stages, required=required, opaque=opaque):
                _, (row,) = self.payload("third_start", "-G", f"STAGES={stages}", "-G", f"OPAQUE={opaque}",
                                         "--sync-stages", str(required))
                self.assertEqual(row["hold_check"]["status"], status)

    def test_required_stages_reach_the_search(self):
        _, (row,) = self.payload("held_4phase", "--sync-stages", "3")
        self.assertEqual(row["hold_check"]["status"], "unproven")
        self.assertIn("r2 is used after 2 synchronizer stages, fewer than the required 3", row["hold_check"]["reason"])

    def test_scopes_that_repeat_a_name_are_kept_apart(self):
        _, rows = self.payload("scopes")
        self.assertEqual({(r["source"], r["dest"]): r["hold_check"]["status"] for r in rows}, {
            ("scopes.g_tx.data_a", "scopes.data_b"): "proven",
            ("scopes.g_tx.data_a", "scopes.g_rx.data_b"): "proven",
            ("scopes.g_ch.g_tx.data_a", "scopes.g_ch.g_rx.data_b"): "violated",
            ("scopes.g_tx.data_a", "scopes.g_mon.data_b"): "violated"})

    def test_every_receiving_clock_needs_a_proof(self):
        for both, statuses in ((1, ("proven", "proven")), (0, ("proven", "violated"))):
            with self.subTest(both=both):
                _, rows = self.payload("receivers", "-G", f"BOTH={both}")
                self.assertEqual({r["dest"]: r["hold_check"]["status"] for r in rows},
                                 dict(zip(("receivers.data_b", "receivers.g_c.data_b"), statuses)))
                for row in rows:
                    self.assertIn(". [Ac_cdc11] Signal", row["recommendation"])

    def test_hint_about_the_name_is_not_a_second_finding(self):
        with tempfile.TemporaryDirectory() as tmp:
            rtl = Path(tmp, "named.sv")
            rtl.write_text(RTL[0].read_text().replace("data_a", "data_a_cfg_q"))
            for top, count in (("held_4phase", 0), ("run_ack_output", 1), ("run_counter", 1)):
                with self.subTest(top=top):
                    proc = subprocess.run([BINARY, "cdc", "--top", top, rtl, "--format", "json", "-o", "out", "-q"],
                                          cwd=tmp, check=False)
                    self.assertIn(proc.returncode, range(255))
                    report = json.loads(Path(tmp, "out/cdc_report.json").read_text())["crossings"]
                    hint, = (c for c in report if c["rule"] == "Ac_cdc12" and c["source"].endswith("_cfg_q"))
                    self.assertEqual((hint["category"], "hold_check" in hint), ("INFO", False))
                    self.assertEqual([c["rule"] for c in report].count("Ac_cdc15"), count)

    def test_counter_enabled_ack_during_reset(self):
        for step, guard, expected in (
                ("2'd1", "send && ready", "proven"),
                ("2'd3", "send && ready", "proven"),
                ("2'd0", "send && ready", "conditional"),
                ("2'd2", "send && ready", "conditional"),
                ("send", "send && ready", "conditional"),
                ("rst_n ? 2'd1 : 2'd0", "send && ready", "conditional"),
                ("2'd1", "send", "violated")):
            with self.subTest(step=step, guard=guard), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "scheduled.sv")
                path.write_text(f"""
module transfer(input logic clk_a, clk_b, rst_n, send, d, output logic data_b);
    logic req, ack, a1, a2, b1, b2, data_a;
    logic [1:0] count;
    wire ready = req == a2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 0; a1 <= 0; a2 <= 0; data_a <= 0; end
        else begin
            a1 <= ack; a2 <= a1;
            if (send && ready) req <= ~req;
            if ({guard}) data_a <= d;
        end
    always_ff @(posedge clk_b) begin
        b1 <= req; b2 <= b1;
        count <= count + ({step});
        if (b2 != ack && count == 2'd3) begin
            ack <= b2;
            data_b <= data_a;
        end
    end
endmodule
""")
                _, (row,) = self.payload("transfer", rtl=[path])
                check = row["hold_check"]
                self.assertEqual(check["status"], expected, check)
                if expected == "conditional":
                    # Replay the counter and the two receiving stages from release.
                    boot = check["initial_state_reachability"]
                    state = dict(entry.split("=") for entry in boot["release_state"])
                    count = int(state["count[0]"]) + 2 * int(state["count[1]"])
                    b1, b2, ack = (int(state[k]) for k in ("b1", "b2", "ack"))
                    self.assertEqual([line.split()[0] for line in check["trace"]], ["clk_b", "clk_a", "clk_b"])
                    if count == 3:
                        ack = b2
                    delta = {"2'd0": 0, "2'd2": 2, "send": int("send=1" in check["trace"][0]),
                             "rst_n ? 2'd1 : 2'd0": 1}
                    self.assertEqual((count + delta[step]) % 4, 3)
                    self.assertNotEqual(b1, ack)
                    self.assertIn("data_b 0->1 (capture)", check["trace"][-1])
                if expected == "proven":
                    self.assertIn("The reset covers at least 6 clk_b edges.", check["assumptions"])
                    self.assertIn("at least 6 clk_b edges", row["recommendation"])
                    # A delayed return must not borrow the bound on the first register.
                    rtl = path.read_text().replace("logic req, ack,", "logic req, seen, ack,")
                    rtl = rtl.replace("b2 != ack", "b2 != seen").replace("ack <= b2;", "seen <= b2;")
                    path.write_text(rtl.replace("b1 <= req;", "ack <= seen; b1 <= req;"))
                    _, (row,) = self.payload("transfer", rtl=[path])
                    self.assertEqual(row["hold_check"]["status"], "proven")
                    self.assertIn("The reset covers at least 7 clk_b edges.", row["hold_check"]["assumptions"])

    def test_proof_without_a_reset_says_so(self):
        # Such a proof does not clear a violation. The structure alone makes the held ones a mux_sync.
        for top, category in (("held_initial", "INFO"), ("held_power_on", "INFO"), ("raw_initial", "VIOLATION")):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                self.assertEqual((row["category"], row["hold_check"]["status"]), (category, "proven"))
                self.assertIn("relies on declared initial values", row["hold_check"]["reason"])

    def test_pin_that_blocks_a_reset_has_to_stay_inactive(self):
        for top, category in (("held_scan_block", "INFO"), ("held_scan_name", "INFO"),
                              ("raw_reset_block", "VIOLATION")):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                self.assertEqual((row["category"], row["hold_check"]["status"]), (category, "proven"))
                self.assertEqual("assumes that bypass, which is not named" in row["hold_check"]["reason"],
                                 top == "raw_reset_block")

    def test_assumptions_are_listed(self):
        for top, wanted in (
                ("held_4phase", ["rst_n stays inactive after the start."]),
                ("held_two_resets", [("rst_a_n and rst_b_n stay inactive after the start, "
                                     "and none of them is asserted alone.")]),
                ("held_sync_reset", ["rst_n is a synchronous reset and stays inactive after the start.",
                                     "The reset lasts until r2, ack_b, r1, req_a and others settle."]),
                ("held_test_mode", ["rst_n stays inactive after the start.",
                                    ("The reset lasts until u_rx.u_sync.q, u_rx.ack_q, u_rx.u_sync.m, u_tx.data_a "
                                    "and others settle."),
                                    "test_mode selects a reset and does not change."]),
                ("held_many_resets", [("rst2_n, rst1_n, rst3_n, rst0_n, rst5_n and rst4_n stay inactive after the "
                                      "start, and none of them is asserted alone.")]),
                ("held_config_reset", [("rst_n and por_n stay inactive after the start, "
                                       "and none of them is asserted alone.")]),
                ("held_gated_reset", ["rst_n stays inactive after the start.", "The reset lasts until req settles."]),
                ("held_reset_gate", ["rst_n stays inactive after the start.", "The reset lasts until ack settles."]),
                ("held_free_divider", ["rst_n stays inactive after the start.",
                                       "The reset lasts until r2, ack and r1 settle."]),
                ("held_divided_gate", ["rst_n stays inactive after the start.", "The reset lasts until ack settles."]),
                ("held_first_load", ["rst_n stays inactive after the start.", "The reset lasts until data_a settles."]),
                ("held_scan_block", ["rst_n stays inactive after the start.", "scan_mode stays at 0."]),
                ("held_gated_payload", ["rst_n stays inactive after the start.", "scan_mode stays at 0."]),
                ("run_test_mode", ["rst_n stays inactive after the start.",
                                   "The reset lasts until data_a, req and u_sync.q settle.",
                                   "test_mode stays at 1."]),
                ("held_quiet_test", [("rst_n and scan_rst_n stay inactive after the start, "
                                     "and none of them is asserted alone."),
                                     "test_mode selects a reset and does not change."]),
                ("run_quiet_pin", [("rst_n and scan_rst_n stay inactive after the start, "
                                   "and none of them is asserted alone."),
                                   "quiet starts at 1.", "func_n stays at 0."]),
                ("run_async_load", ["rst_n stays inactive after the start.", "a1 and a2 start at 0."]),
                ("run_preset_ack", ["rst_n stays inactive after the start.", "live starts at 0.", "ack starts at 1."]),
                ("run_either_reset", ["rst_n stays inactive after the start.", "on and req start at 0."]),
                ("run_reset_edge", ["rst_n stays inactive after the start.", "on starts at 0."]),
                ("run_other_reset", ["rst_n stays inactive after the start.", "data_a starts at 0."])):
            with self.subTest(top=top):
                _, (row,) = self.payload(top)
                self.assertEqual(row["hold_check"]["assumptions"], wanted)

    def test_sgdc_reset_is_a_reset(self):
        clocks = ("current_design sgdc_reset\nclock -name clk_a -domain A -period 10\n"
                  "clock -name clk_b -domain B -period 13\n")
        for sgdc, status in ((clocks, "violated"), (clocks + "reset -name wipe -value 1\n", "proven"),
                             (clocks + "reset -name wipe -value 0\n", "violated")):
            with self.subTest(sgdc=sgdc):
                _, (row,) = self.payload("sgdc_reset", sgdc=sgdc)
                self.assertEqual(row["hold_check"]["status"], status)

    def test_pin_without_a_reset_name_has_to_be_declared(self):
        # wipe clears one end, so it can be a pulse. pok is the only reset of its design.
        for top, pin, value, undeclared in (("sgdc_clear", "wipe", 1, "violated"), ("sgdc_pok", "pok", 0, "proven")):
            clocks = (f"current_design {top}\nclock -name clk_a -domain A -period 10\n"
                      "clock -name clk_b -domain B -period 13\n")
            for sgdc, result in ((clocks, ("VIOLATION", undeclared)),
                                 (clocks + f"reset -name {pin} -value {value}\n", ("INFO", "proven"))):
                with self.subTest(sgdc=sgdc):
                    _, (row,) = self.payload(top, sgdc=sgdc)
                    self.assertEqual((row["category"], row["hold_check"]["status"]), result)
                    self.assertEqual("pok, which is not named or declared as a reset" in row["hold_check"]["reason"],
                                     result == ("VIOLATION", "proven"))
        # At the wrong level, the declaration does not describe the pin.
        for top, pin, value in (("sgdc_clear", "wipe", 0), ("sgdc_pok", "pok", 1)):
            with self.subTest(top=top, pin=pin, value=value):
                _, (row,) = self.payload(top, sgdc=f"current_design {top}\nclock -name clk_a -domain A -period 10\n"
                                                   "clock -name clk_b -domain B -period 13\n"
                                                   f"reset -name {pin} -value {value}\n")
                self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "proven"))
                self.assertIn(", which is named or declared as a reset at the other level, stays inactive.",
                              row["hold_check"]["reason"])
        # Two declarations of a pin that differ do not either, whatever their names are.
        for name in ("a_wipe", "z_wipe"):
            rtl = RTL[1].read_text().replace("wire clear_n = rst_n & ~wipe;",
                                             f"wire {name} = wipe; wire clear_n = rst_n & ~{name};")
            for value in (0, 1):
                with self.subTest(name=name, value=value), tempfile.TemporaryDirectory() as tmp:
                    Path(tmp, "top.sv").write_text(rtl)
                    _, (row,) = self.payload(
                        "sgdc_clear", rtl=[RTL[0], Path(tmp, "top.sv")],
                        sgdc="current_design sgdc_clear\nclock -name clk_a -domain A -period 10\n"
                             f"clock -name clk_b -domain B -period 13\nreset -name wipe -value {value}\n"
                             f"reset -name {name} -value {1 - value}\n")
                    self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "violated"))
        for top, pins in (("held_clear_both", "aux, which is not named or declared as a reset, stays inactive."),
                          ("held_unnamed_plain", ("pok_b and pok_a, which are not named or declared as resets, "
                                                 "stay inactive."))):
            _, (row,) = self.payload(top)
            self.assertIn(pins, row["hold_check"]["reason"])

    def test_common_names_of_resets(self):
        text = RTL[1].read_text()
        for names, category in (("rst1_n wrst_n trst_ni rstni nTRST PORESETn por_b sysrst_n rstz", "INFO"),
                                ("first_n burst_n export_n", "VIOLATION")):
            for name in names.split():
                with self.subTest(name=name), tempfile.TemporaryDirectory() as tmp:
                    Path(tmp, "named.sv").write_text(re.sub(r"\bpok\b", name, text))
                    _, (row,) = self.payload("sgdc_pok", rtl=[RTL[0], Path(tmp, "named.sv")])
                    self.assertEqual((row["category"], row["hold_check"]["status"]), (category, "proven"))

    def test_field_or_bit_can_be_declared_as_a_reset(self):
        clocks = ("current_design sgdc_fields\nclock -name clk_a -domain A -period 10\n"
                  "clock -name clk_b -domain B -period 13\n")
        # The other bit of the field resets nothing, and then a pin that clears one side can be a pulse.
        for pins, result in (((), ("VIOLATION", "proven")), (("wipe",), ("INFO", "proven")),
                             (("wipe.sender", "wipe.receiver[1]"), ("INFO", "proven")),
                             (("wipe.sender", "wipe.receiver"), ("INFO", "proven")),
                             (("wipe.sender", "wipe.receiver[0]"), ("VIOLATION", "violated")),
                             # The pin of a child is the inverted bit, and names that bit as the reset.
                             (("genblk1.u_tx.rst_n", "genblk2[0].u_rx.rst_n"), ("INFO", "proven")),
                             (("genblk1/u_tx/rst_n", "sgdc_fields.genblk2[0].u_rx.u_sync.rst_n"), ("INFO", "proven")),
                             # They mean fewer bits than the word does, so they decide.
                             (("wipe -value 0", "genblk1.u_tx.rst_n", "genblk2[0].u_rx.rst_n"), ("INFO", "proven")),
                             # Two that differ do not count, but the one of the word does.
                             (("wipe", "wipe.sender -value 0", "genblk1.u_tx.rst_n"), ("INFO", "proven")),
                             (("wipe.sender", "genblk1.u_tx.rst_n"), ("VIOLATION", "violated"))):
            with self.subTest(pins=pins):
                declared = (pin if "-value" in pin else f"{pin} -value {int(pin[0] == 'w')}" for pin in pins)
                _, (row,) = self.payload("sgdc_fields", sgdc=clocks + "".join(f"reset -name {x}\n" for x in declared))
                self.assertEqual((row["category"], row["hold_check"]["status"]), result)

    def test_only_clocks_that_tick_together_are_one(self):
        top = "sgdc_clock"
        clock = "current_design sgdc_clock\nclock -name clk_a -domain A -period 10\n"
        for b, c, extra, verdict in (
                ("D -period 13", "D -period 13", "", ("INFO", "mux_sync", "proven")),
                # A trace needs clocks that are known to be unrelated.
                ("D -period 13", "D -period 26", "", ("VIOLATION", "none", "unproven")),
                ("D -period 12 -edge {0 6}", "D -period 12 -edge {3 9}", "", ("VIOLATION", "none", "unproven")),
                ("D -period 13", "E -period 13", "", ("VIOLATION", "none", "violated")),
                ("D -period 13 -tag B", "D -period 13 -tag C",
                 "sg_clock_group -asynchronous -group1 B -group2 C\n", ("VIOLATION", "none", "violated"))):
            with self.subTest(b=b, c=c, extra=extra):
                _, (row,) = self.payload(top, sgdc=f"{clock}clock -name clk_b -domain {b}\n"
                                                   f"clock -name clk_c -domain {c}\n{extra}")
                self.assertEqual((row["category"], row["sync_type"], row["hold_check"]["status"]), verdict)
        _, (row,) = self.payload(top)
        self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "violated"))

    def test_free_running_payload_is_a_violation(self):
        # No environment can hold a register that updates itself on every
        # clock. Only a source clock slower than the whole transfer can.
        for period, code in ((10, 1), (38, 1), (39, 0), (None, 0)):
            with self.subTest(period=period):
                sdc = {} if period is None else {
                    "sdc": f"create_clock -name clk_a -period {period} [get_ports clk_a]\n"
                           "create_clock -name clk_b -period 13 [get_ports clk_b]\n"
                           "set_clock_groups -asynchronous -group clk_a -group clk_b\n"}
                got, (row,) = self.payload("run_counter", **sdc)
                self.assertEqual((got, row["category"], row["rule"], row["hold_check"]["status"]),
                                 (code, "VIOLATION" if code else "CAUTION", "Ac_cdc15", "violated"))
                self.assertNotIn("--declare", row["recommendation"])
                self.assertIn("counterexample", row["recommendation"])

    def test_one_free_running_bit_is_enough(self):
        # With N synchronizer stages, the source has to be slower than N + 1 receiving clocks.
        for stages, period, receiver, category in (
                (2, 38, 13, "VIOLATION"), (2, 39, 13, "CAUTION"), (3, 51, 13, "VIOLATION"), (3, 52, 13, "CAUTION"),
                (2, 3.89, 1.3, "VIOLATION"), (2, 3.9, 1.3, "CAUTION"), (2, 19.2, 6.4, "CAUTION")):
            with self.subTest(stages=stages, period=period):
                _, (row,) = self.payload(
                    "run_toggle_bit", "--sync-stages", str(stages),
                    sdc=f"create_clock -name clk_a -period {period} [get_ports clk_a]\n"
                        f"create_clock -name clk_b -period {receiver} [get_ports clk_b]\n"
                        "set_clock_groups -asynchronous -group clk_a -group clk_b\n")
                self.assertEqual((row["category"], row["rule"]), (category, "Ac_cdc15"))

    @staticmethod
    def handshake(n, m):
        def chain(prefix, count, source):
            names = [f"{prefix}{i + 1}" for i in range(count)]
            copies = " ".join(f"{dst} <= {src};" for dst, src in zip(names, [source, *names[:-1]]))
            return "logic " + ", ".join(names) + ";", " ".join(f"{x} <= 0;" for x in names), copies

        a, clear_a, copy_a = chain("a", m, "ack")
        b, clear_b, copy_b = chain("b", n, "req")
        return f"""
module transfer(input logic clk_a, clk_b, rst_n, send, d, output logic data_b);
    logic req, ack, data_a;
    {a}
    {b}
    wire ready = req == a{m};
    always_ff @(posedge clk_a)
        if (!rst_n) begin req <= 0; data_a <= 0; {clear_a} end
        else begin
            {copy_a}
            if (send && ready) req <= ~req;
            if (ready && send) data_a <= d;
        end
    always_ff @(posedge clk_b)
        if (!rst_n) begin ack <= 0; data_b <= 0; {clear_b} end
        else begin
            {copy_b}
            ack <= b{n};
            if (b{n} != ack) data_b <= data_a;
        end
endmodule
"""

    def test_synchronizer_delay_retains_the_actual_capture_edge(self):
        for n, m in ((93, 2), (128, 2), (37, 37), (128, 128), (256, 256)):
            design = self.handshake(n, m)
            early = design.replace("ready && send", "send")
            cases = {"held": (design, "proven"), "overwrite": (early, "violated")}
            if n == 37:
                # Two requests in flight invalidate a single delay counter.
                cases["overlap"] = (design.replace("send && ready", "send"), "violated")
                cases["mixed_reset"] = (design.replace("b17 <= 0;", "b17 <= 1;"), "violated")
            if (n, m) == (128, 2):
                cases["tap"] = (design.replace("ack <= b128;", "ack <= b64;"), "violated")
                cases["idle_high"] = (early.replace("<= 0;", "<= 1;"), "violated")
            if m == 128:
                bus = design.replace("send, d, output logic", "send, input logic [3:0] d, output logic [3:0]")
                cases["bus"] = (bus.replace("ack, data_a;", "ack; logic [3:0] data_a;"), "proven")
            for case, (rtl, expected) in cases.items():
                with self.subTest(n=n, m=m, case=case), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp, "delay.sv")
                    path.write_text(rtl)
                    _, rows = self.crossings("transfer", "--strict", rtl=[path])
                    by_dest = {row["dest"]: row for row in rows}
                    check = by_dest["transfer.data_b"]["hold_check"]
                    self.assertEqual(check["status"], expected, check["reason"])
                    if case in ("held", "overwrite", "bus"):
                        self.assertEqual(by_dest["transfer.b1"]["sync_stages"], n)
                        self.assertEqual(by_dest["transfer.a1"]["sync_stages"], m)
                    if case in ("overwrite", "idle_high"):
                        trace = check["trace"]
                        self.assertEqual(len(trace), n + 3)
                        change = "1->0" if case == "idle_high" else "0->1"
                        for i in range(1, n + 1):
                            self.assertIn(f"b{i} {change}", trace[i])
                        self.assertIn("data_b captures data_a", trace[-1])

    def middle_clock(self, n, gate):
        mid = n // 2
        base = self.handshake(n, 2).replace("ready && send", "send")
        base = base.replace("send, d,", "send, d, en, clk_c,")
        clear, copy = f"b{mid} <= 0;", f"b{mid} <= b{mid - 1};"
        base = base.replace(clear, "").replace(copy, "")
        return base.replace("endmodule", f"""
    wire mid_clk = {gate};
    always_ff @(posedge mid_clk)
        if (!rst_n) {clear}
        else {copy}
endmodule""")

    def test_delay_preserves_each_clock_edge(self):
        for n in (6, 128):
            for gate in ("clk_c", "clk_b & en", "clk_b & req", "clk_b & rst_n"):
                with self.subTest(n=n, gate=gate), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp, "delay.sv")
                    path.write_text(self.middle_clock(n, gate))
                    _, (row,) = self.payload("transfer", "--strict", rtl=[path])
                    check = row["hold_check"]
                    if gate in ("clk_b & req", "clk_b & rst_n"):
                        self.assertEqual(check["status"], "unproven")
                        continue
                    self.assertEqual(check["status"], "violated", check["reason"])
                    if gate == "clk_b & en":
                        self.assertIn("en stays at 1.", check["assumptions"])
                    trace = check["trace"]
                    self.assertEqual(len(trace), n + 3)
                    for i in range(1, n + 1):
                        clock = "clk_c" if gate == "clk_c" and i == n // 2 else "clk_b"
                        self.assertTrue(trace[i].startswith(clock + " edge:"), trace[i])
                        self.assertIn(f"b{i} 0->1", trace[i])
                    self.assertIn("data_b captures data_a", trace[-1])

    def test_open_gate_witness_respects_constraints_and_shared_inputs(self):
        clocks = ("current_design transfer\nclock -name clk_a -domain A -period 10\n"
                  "clock -name clk_b -domain B -period 13\n")
        design = self.middle_clock(6, "clk_b & en")
        for extra, expected in (("clock -name mid_clk -domain A -period 10", "unproven"),
                                ("clock -name mid_clk -domain B -period 26", "unproven"),
                                ("clock -name mid_clk -domain B -period 13", "violated"),
                                ("clock -name en -domain C -period 17", "unproven"),
                                ("reset -name en -value 1", "unproven")):
            with self.subTest(extra=extra), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "delay.sv")
                path.write_text(design)
                _, (row,) = self.payload("transfer", "--strict", rtl=[path], sgdc=clocks + extra + "\n")
                self.assertEqual(row["hold_check"]["status"], expected)
        # A permanently open gate excludes all writes. This is neither
        # a counterexample nor evidence of safety with a changing enable.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "delay.sv")
            path.write_text(design.replace("if (send) data_a", "if (send && !en) data_a"))
            _, (row,) = self.payload("transfer", "--strict", rtl=[path])
            self.assertEqual(row["hold_check"]["status"], "unproven")

    def test_phase_exclusion_with_a_large_unrelated_decode(self):
        # The USB receiver and transmitter act on different phases. Extra
        # local data comparisons must not exhaust the guard proof.
        design = """
module transfer(input logic a, b, d, next_phase, input logic [15:0] x, y, output logic data_b);
    logic data_a, phase;
    logic [15:0] left, right;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge b) begin
        phase <= next_phase;
        left <= x;
        right <= y;
    end
    wire other = (left == right) ^ (x[0] ** y[0]);
    wire event_in = phase ? data_a : other;
    always_ff @(posedge b) data_b <= GUARD && event_in;
endmodule
"""
        for guard in ("!phase", "phase"):
            with self.subTest(guard=guard), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "capture.sv")
                path.write_text(design.replace("GUARD", guard))
                _, (row,) = self.payload("transfer", rtl=[path])
                self.assertEqual(row["hold_check"]["reason"].startswith("No bit of "), guard == "!phase", row)

    def test_mode_can_prove_source_retention_without_proving_the_receiver(self):
        design = """
module transfer(input logic a, b, rst_n, we, hw, sample, input logic [1:0] d, output logic data_b);
    logic [1:0] data_a;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else if (we) data_a <= d;
        UPDATE
    always_ff @(posedge b) if (sample) data_b <= data_a[0];
endmodule
"""
        inactive = "set_case_analysis -name rst_n -value 1\n"
        frozen = "set_case_analysis -name we -value 0\n"
        for mode, update, expected in (
            (inactive + frozen, "", True),
            (inactive, "", False),
            (frozen, "", False),
            (inactive + frozen, "else if (hw) data_a[0] <= d[0];", False),
            (inactive + frozen, "else if (hw) data_a[1] <= d[1];", False),
            (inactive + "quasi_static -name data_a\n", "", False),
        ):
            with self.subTest(mode=mode, update=update), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "capture.sv")
                path.write_text(design.replace("UPDATE", update))
                _, rows = self.crossings("transfer", rtl=[path], sgdc="current_design transfer\nclock -name a -domain A\n" + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["dest"] == "transfer.data_b"
                        and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("source_invariant", False), expected, row)
                if "data_a[1]" in update:
                    self.assertEqual(check.get("invariant_bits"), ["data_a[0]"], row)
                    self.assertEqual(row["category"], "VIOLATION")
                if expected:
                    self.assertEqual(check["status"], "proven")
                    self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
                    self.assertIn("SGDC set_case_analysis fixes transfer.we to 0.", check["assumptions"])
                    self.assertIn("SGDC set_case_analysis fixes transfer.rst_n to 1.", check["assumptions"])
                    self.assertNotIn("step_limit", check)
                    self.assertFalse(check.get("trace"))

    def test_retention_proof_does_not_need_a_receiver_memory_model(self):
        design = """
module transfer(input logic a, b, d, we, rst_n, sample, input logic [15:0] addr, output logic data_b);
    logic data_a;
    logic mem [65536];
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else if (we) data_a <= d;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        sgdc = "current_design transfer\nclock -name a -domain A\nset_case_analysis -name rst_n -value 1\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(design)
            for freeze in (False, True):
                mode = sgdc + ("set_case_analysis -name we -value 0\n" if freeze else "")
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(row["category"], "VIOLATION")
                self.assertEqual(check.get("source_invariant", False), freeze, row)
                if not freeze:
                    self.assertIn("cannot be modelled", check["reason"])

    def test_reset_invariant_preserves_software_mask_and_live_event(self):
        design = """
module transfer(input logic a, b, rst_n, other_n, we, d, event_i, sample,
                input logic [15:0] addr, output logic data_b);
    logic data_a, mask;
    logic mem [65536];
    always_ff @(posedge a or negedge CONTROL)
        if (!CONTROL) mask <= INIT;
        else if (we) mask <= d;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else data_a <= mask & event_i;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        reset = "reset -name rst_n -value 0 -async\n"
        locked = "set_case_analysis -name we -value 0\n"
        for mode, control, init, stable in (
            (reset + locked, "rst_n", 0, True),
            (reset, "rst_n", 0, False),
            (locked, "rst_n", 0, False),
            (reset + locked, "other_n", 0, False),
            (reset + locked, "rst_n", 1, False),
            (reset.replace("-async", "-sync") + locked, "rst_n", 0, False),
            (reset.replace("value 0", "value 1") + locked, "rst_n", 0, False),
            (reset + "quasi_static -name mask\n", "rst_n", 0, False),
        ):
            with self.subTest(mode=mode, control=control, init=init), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("CONTROL", control).replace("INIT", str(init)))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_invariant", False), stable, row)
                self.assertEqual(row["category"], "VIOLATION")
                self.assertNotIn("source_invariant", check)
                if stable:
                    self.assertEqual(check["status"], "proven")
                    self.assertIn("transfer.rst_n", " ".join(check["assumptions"]))
                    self.assertIn("transfer.we", " ".join(check["assumptions"]))
                    self.assertIn("mask", check["reason"])

    def test_shared_source_excludes_its_mode_register_as_reader(self):
        design = """
module transfer(input logic a, b, c, rst_n, sample, input logic [7:0] data,
                output logic [7:0] x,y, output logic [1:0] mode);
    logic [7:0] sender;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) sender <= 0;
        else if (mode[1]) sender <= data;
    always_ff @(posedge b) if (sample) x <= sender;
    always_ff @(posedge c) if (sample) y <= sender;
    always_ff @(posedge b) if (sample) mode <= sender[1:0];
endmodule
"""
        mode = """
current_design transfer
clock -name a -domain A
clock -name b -domain B
clock -name c -domain C
reset -name rst_n -value 0 -async
set_case_analysis -name mode[1] -value 0
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(design)
            for args, status in ((("--hold-depth", "1"), "unproven"), ((), "conditional")):
                _, rows = self.crossings("transfer", *args, rtl=[path], sgdc=mode)
                checks = {r["dest"]: r["hold_check"] for r in rows if r["source"] == "transfer.sender"}
                self.assertTrue(checks["transfer.x"]["source_invariant"])
                self.assertEqual(checks["transfer.x"], checks["transfer.y"])
                # The third reader supplies the write mode. Its own value
                # cannot be an independent assumption for this transfer.
                self.assertEqual(checks["transfer.mode"]["status"], status)
                self.assertNotIn("source_invariant", checks["transfer.mode"])

    def test_source_invariant_uses_the_selected_vector_bit_after_release(self):
        design = """
module transfer(input logic a, b, reset, d, sample, input logic [1:0] mode,
                input logic [15:0] addr, output logic [1:0] data_b);
    logic [1:0] data_a;
    logic [1:0] mem [65536];
    always_ff @(posedge a or posedge reset)
        if (reset) data_a <= 2'b10;
        else if (mode[1]) data_a <= {d, ~d};
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name reset -value 1 -async\n"
        for index, level, stable in ((1, 0, True), (1, 1, False), (0, 0, False)):
            with self.subTest(index=index, level=level), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design)
                sgdc = base + f"set_case_analysis -name mode[{index}] -value {level}\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=sgdc)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("source_invariant", False), stable, row)
                if stable:
                    self.assertNotIn("reset_invariant", check)
                    self.assertIn("transfer.reset", " ".join(check["assumptions"]))
                    self.assertIn("mode[1] to 0", " ".join(check["assumptions"]))

    def test_selected_scan_pin_excludes_only_the_blocked_reset_path(self):
        design = """
module transfer(input logic a, b, d, rst_n, sample, input logic [0:1] scan,
                output logic data_b);
    logic data_a;
    wire clear_n = scan[0] ? data_a : rst_n;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge b or negedge clear_n)
        if (!clear_n) data_b <= 0;
        else if (sample) data_b <= d;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        for index, level, blocked in ((0, 0, True), (0, 1, False), (1, 0, False)):
            with self.subTest(index=index, level=level), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design)
                sgdc = base + f"set_case_analysis -name scan[{index}] -value {level}\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=sgdc)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check["status"] == "proven", blocked, row)
                if blocked:
                    self.assertIn("scan[0] to 0", " ".join(check["assumptions"]))

    def test_held_reset_requires_constant_async_load_on_every_source_bit(self):
        design = """
module transfer(input logic a, b, csb, scan, rst_n, sample, input logic [1:0] d,
                input logic [15:0] addr, output logic [1:0] data_b);
    logic [1:0] data_a;
    logic [1:0] mem [65536];
    wire local_n = scan ? rst_n : (rst_n & !csb);
    always_ff @(posedge a EVENT)
        if (!local_n) data_a <= LOAD;
        else data_a <= d;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        event = "or negedge local_n"
        cases = ((0, 1, event, "2'b10", True), (1, 1, event, "2'b10", False),
                 (0, 0, event, "2'b10", False), (0, 1, "", "2'b10", False),
                 (0, 1, event, "{1'b1, d[0]}", False))
        for scan, csb, edge, load, stable in cases:
            with self.subTest(scan=scan, csb=csb, edge=edge, load=load), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("EVENT", edge).replace("LOAD", load))
                mode = f"set_case_analysis -name scan -value {scan}\nset_case_analysis -name csb -value {csb}\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_held", False), stable, row)
                self.assertEqual(row["category"], "VIOLATION")
                if stable:
                    self.assertIn("csb to 1", " ".join(check["assumptions"]))
                    self.assertNotIn("reset_invariant", check)

    def test_reset_invariant_tracks_reachable_control_encodings(self):
        design = """
module transfer(input logic a, b, rst_n, request, step, error, sample,
                input logic [15:0] addr, output logic data_b);
    logic [3:0] state;
    logic [3:0] ack;
    logic [3:0] mem [65536];
    always_ff @(posedge a or negedge rst_n) begin
        if (!rst_n) begin state <= 0; ack <= 5; end
        else begin
            case (state)
                0,1,2,3: if (step) state <= state + 1'b1;
                4: if (request) state <= 7;
                default: state <= 0;
            endcase
            ack <= state == RESPONSE && !error ? 10 : 5;
        end
    end
    always_ff @(posedge b) if (sample) mem[addr] <= ack;
    assign data_b = ^mem[addr];
endmodule
"""
        sgdc = "current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
        for response, mode, expected in ((7, True, True), (7, False, False), (4, True, False)):
            with self.subTest(response=response, mode=mode), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("RESPONSE", str(response)))
                idle = "set_case_analysis -name request -value 0\n" if mode else ""
                _, rows = self.crossings("transfer", rtl=[path], sgdc=sgdc + idle)
                row, = [r for r in rows if r["source"] == "transfer.ack" and r["dest"].startswith("transfer.mem")
                        and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_invariant", False), expected, row)
                if expected:
                    self.assertIn("5 reachable", check["reason"])
                    self.assertEqual(row["category"], "VIOLATION")

        # Four-state default arms and independent samples of an
        # uninitialized asynchronous input can break bit correlation.
        for expr, declaration in (("1'bx", ""), ("unknown", "wire unknown;"),
                                  ("unknown", "logic unknown; always_ff @(posedge b) unknown <= step;")):
            with self.subTest(expr=expr, declaration=declaration), tempfile.TemporaryDirectory() as tmp:
                rtl = design[:design.index("            case (state)")] + """
            state <= {4{VALUE}};
            case (state) 0,15: ack <= 5; default: ack <= 10; endcase
""" + design[design.index("        end\n    end\n    always_ff @(posedge b)"):]
                path = Path(tmp, "transfer.sv")
                path.write_text(rtl.replace("VALUE", expr).replace("logic [3:0] state;", "logic [3:0] state; " + declaration))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=sgdc)
                row, = [r for r in rows if r["source"] == "transfer.ack" and r["dest"].startswith("transfer.mem")
                        and r["rule"] == "Ac_cdc01"]
                self.assertEqual(row["hold_check"]["status"], "unproven", row)

    def test_controller_with_inductive_guard(self):
        # The remote request stays low only if both command sources
        # are idle. The local state can still visit all five wait states.
        rtl = """
module transfer(input logic a, b, ra_n, rb_n, sw, tap, step, sample,
                input logic [15:0] addr, output logic data_b);
    logic request, first, second, ack, retry;
    logic [7:0] remote;
    logic [2:0] state;
    logic mem [65536];
    always_ff @(posedge b or negedge rb_n) begin
        if (!rb_n) begin remote <= 8'ha8; request <= 0; end
        else case (remote)
            8'ha8: if (step) remote <= 8'hbf;
            8'hbf: if (sw || tap) remote <= 8'h45;
            8'h45: request <= 1;
            default: remote <= 8'ha8;
        endcase
    end
    always_ff @(posedge a or negedge ra_n) begin
        if (!ra_n) begin first <= 0; second <= INIT; state <= 0; ack <= 0; retry <= 0; end
        else begin
            retry <= sw || tap;
            first <= request;
            second <= first;
            case (state)
                0: if (step || retry) state <= 1;
                1,2,3: if (step) state <= state + 1'b1;
                4: if (second) state <= 5;
                   else if (BYPASS) state <= 6;
                5: if (step) state <= 6;
                6: if (step) state <= 7;
                default: state <= 0;
            endcase
            ack <= state == 7;
        end
    end
    always_ff @(posedge b) if (sample) mem[addr] <= ack;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nclock -name b -domain B\n"
        base += "reset -name ra_n -value 0 -async\n"
        reset = "reset -name rb_n -value 0 -async\n"
        sw = "set_case_analysis -name sw -value 0\n"
        tap = "set_case_analysis -name tap -value 0\n"
        for mode, init, bypass, held in (
            (reset + sw + tap, "0", "0", True),
            (sw + tap, "0", "0", False),
            (reset + sw, "0", "0", False),
            (reset + tap, "0", "0", False),
            (reset + sw + tap, "1", "0", False),
            (reset + sw + tap, "0", "step", False),
        ):
            with self.subTest(mode=mode, init=init, bypass=bypass), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                variant = rtl
                if bypass == "step":
                    # The shorter guarded path must fail first. After proving
                    # the guard, the search must still find the longer bypass.
                    variant = rtl.replace("if (second) state <= 5", "if (second) state <= 6")
                    variant = variant.replace("if (BYPASS) state <= 6", "if (BYPASS) state <= 5")
                path.write_text(variant.replace("INIT", init).replace("BYPASS", bypass))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.ack" and r["dest"].startswith("transfer.mem")
                        and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_invariant", False), held, row)
                if held:
                    self.assertIn("5 reachable", check["reason"])
                    self.assertIn("second", check["reason"])
                    for name in ("ra_n", "rb_n", "together"):
                        self.assertIn(name, " ".join(check["assumptions"]))
                    self.assertEqual(row["category"], "VIOLATION")

    def test_settled_sender_needs_two_completed_shared_edges(self):
        design = """
module transfer(input logic main, csr, other, rst_n, cfg_n, write, data, run, sample,
                input logic [15:0] addr, output logic out);
    logic cfg, first, second, enabled, running;
    logic mem [65536];
    always_ff @(posedge csr or negedge cfg_n)
        if (!cfg_n) cfg <= 1;
        else if (write) cfg <= data;
    always_ff @(posedge main or negedge rst_n)
        if (!rst_n) {second,first} <= '0;
        else {second,first} <= {first,cfg};
    always_ff @(posedge MARKER_CLOCK or negedge rst_n)
        if (!rst_n) {running,enabled} <= MARKER_BASE;
        else {running,enabled} <= {enabled,run};
    always_ff @(posedge csr) if (sample) mem[addr] <= second;
    assign out = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name main -domain M\nclock -name csr -domain C\n"
        base += "reset -name rst_n -value 0 -async\n"
        for marker, clock, initial, quiet, reset, valid in (
            ("running", "main", "'0", True, True, True),
            ("enabled", "main", "'0", True, True, False),
            ("running", "other", "'0", True, True, False),
            ("running", "main", "2'b01", True, True, False),
            ("running", "main", "'0", False, True, False),
            ("running", "main", "'0", True, False, False),
            ("first", "main", "'0", True, True, False),
        ):
            with self.subTest(marker=marker, clock=clock, initial=initial, quiet=quiet, reset=reset), \
                    tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("MARKER_CLOCK", clock).replace("MARKER_BASE", initial))
                mode = base + f"set_case_analysis -name {marker} -value 1\n"
                if quiet:
                    mode += "set_case_analysis -name write -value 0\n"
                if reset:
                    mode += "reset -name cfg_n -value 0 -async\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
                row, = [r for r in rows if r["source"] == "transfer.second" and r["dest"].startswith("transfer.mem")]
                self.assertEqual(row["category"], "VIOLATION", row)
                check = row["hold_check"]
                self.assertEqual(check.get("settled_invariant", False), valid, row)
                if valid:
                    self.assertIn("running", " ".join(check["assumptions"]))
                    self.assertNotIn("reset_invariant", check)

        # An unavailable clock or a marker tied low cannot establish
        # that two edges have already completed.
        for tie in ("main", "run", "gated"):
            with self.subTest(tie=tie), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                rtl = design.replace("MARKER_CLOCK", "marker_clk").replace("MARKER_BASE", "'0")
                gate = "main & ~write" if tie == "gated" else "main"
                path.write_text(rtl.replace("    logic cfg,", f"    wire marker_clk = {gate};\n    logic cfg,"))
                mode = base + "reset -name cfg_n -value 0 -async\nset_case_analysis -name write -value 0\n"
                mode += "set_case_analysis -name running -value 1\n"
                if tie != "gated":
                    mode += f"set_case_analysis -name {tie} -value 0\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
                row, = [r for r in rows if r["source"] == "transfer.second" and r["dest"].startswith("transfer.mem")]
                self.assertNotIn("settled_invariant", row["hold_check"])

    def test_direct_lane_preserves_a_word_proof_on_a_synchronizer(self):
        design = """
module transfer(input logic a,b,rst_n,write, input logic [7:0] din, output logic value);
 logic [7:0] payload;
 logic q,qq;
 always_ff @(posedge a or negedge rst_n) begin
     if(!rst_n) payload<=0;
     else if(write) payload<=din;
     else if(!payload[0]) payload[7:1]<=0;
 end
 always_ff @(posedge b or negedge rst_n)
    if(!rst_n) q<=0;
    else q<=payload[1];
 always_ff @(posedge b or negedge rst_n)
    if(!rst_n) qq<=0;
    else qq<=q;
 assign value=qq;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nclock -name b -domain B\n"
        base += "reset -name rst_n -value 0 -async\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(design)
            for idle in (True, False):
                mode = "set_case_analysis -name write -value 0\n" if idle else ""
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.payload" and r["dest"] == "transfer.q"]
                self.assertEqual((row["category"], row["rule"]), ("CAUTION", "Ac_cdc04"))
                self.assertEqual(row.get("hold_check", {}).get("reset_invariant", False), idle, row)

                if not idle:
                    self.assertEqual(row["hold_check"]["status"], "unproven")
                    self.assertEqual(row["hold_check"]["copy_lanes"],
                                     [{"source_select": "[1]", "dest_select": "", "guarded": False}])
                    self.assertNotIn("direct_capture", row)

    def test_data_hold_skips_only_inactive_launch_logic(self):
        def check(mask, bypass, nodes):
            _, (row,) = self.payload("data_hold_guard", "-G", f"Mask={mask}", "-G", f"Bypass={bypass}",
                                     "--data-hold-bdd-nodes", str(nodes), rtl=[HOLD / "data_hold_guard.sv"])
            return row["hold_check"]

        for mask in (0, 1):
            with self.subTest(mask=mask):
                full = check(mask, 0, 1048576)
                self.assertEqual(full["status"], "violated")
                self.assertEqual(check(mask, 0, 128), full)
                limited = check(mask, 1, 128)
                self.assertEqual(limited["status"], "unproven")
                self.assertEqual(limited["resource_limit"]["kind"], "bdd_nodes")
                self.assertEqual(check(mask, 1, 1048576)["status"], "violated")

    def test_limit_advice_points_to_the_effective_stop_in_each_report(self):
        for suffix, cap, rounds in (("depth", 4, 4), ("bdd-nodes", 1, 0), ("max-steps", 64, 0)):
            flag = "--data-hold-" + suffix
            with self.subTest(flag=flag), tempfile.TemporaryDirectory() as tmp:
                proc = subprocess.run([BINARY, "cdc", "--top", "run_bit", *RTL, "--format", "all",
                                       "--emit-sva", "check.sva", "-o", ".", "-q", flag, str(cap)],
                                      cwd=tmp, text=True, capture_output=True, check=False)
                self.assertIn(proc.returncode, range(255), proc.stderr)
                rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
                row, = [r for r in rows if "hold_check" in r]
                hold = row["hold_check"]
                self.assertEqual(hold["status"], "unproven")
                self.assertIn(flag, hold["limit_advice"])
                self.assertIn(hold["limit_advice"], row["recommendation"])
                self.assertNotIn("--data-hold-extra-steps", row["recommendation"])
                for name in ("cdc_report.md", "check.sva"):
                    text = Path(tmp, name).read_text()
                    self.assertIn(f"Peak rounds: {rounds}.", text)
                    self.assertIn("Tracked register bits:", text)
                    self.assertIn(flag, text)
                    if not rounds:
                        self.assertIn("No target set built", text)

    def test_temporal_depth_and_diagram_limits(self):
        def check(*args):
            _, rows = self.payload("run_bit", *args)
            self.assertEqual(len(rows), 1)
            return rows[0]["hold_check"]

        full = check()
        self.assertEqual(full["status"], "violated")
        for option, kind in (("--hold-depth", "depth"), ("--hold-bdd-nodes", "bdd_nodes")):
            with self.subTest(option=option):
                limited = check(option, "1")
                self.assertEqual(limited["status"], "unproven")
                self.assertFalse(limited["trace"])
                self.assertEqual(limited["resource_limit"]["kind"], kind)
                self.assertEqual(limited["resource_limit"]["limit"], 1)
                self.assertEqual(limited["resource_limit"]["peak_rings"], 1 if kind == "depth" else 0)
        # The counterexample takes five rounds. A truncated search
        # cannot certify the sender, even at the preceding round.
        at_four = check("--hold-depth", "4")
        self.assertEqual(at_four["status"], "unproven")
        self.assertEqual(at_four["resource_limit"]["peak_rings"], 4)
        self.assertEqual(len(full["trace"]), 5)
        self.assertEqual(check("--hold-depth", "5"), full)
        self.assertEqual(check("--hold-bdd-nodes", "64")["status"], "unproven")
        self.assertEqual(check("--hold-bdd-nodes", "128"), full)
        self.assertEqual(check("--hold-depth", "8192", "--hold-bdd-nodes", "2097152"), full)

    def test_gated_copy_retries_after_a_step_limit(self):
        # Plain copies share the first budget but have no conditional capture.
        # The parity sender needs a larger search to replay the gated sample.
        design = """
module transfer(input logic a, b, rst_n, en, input logic [4095:0] data,
                output logic sample, output logic [2047:0] pad);
    logic q, held;
    always_latch if (!b) held <= en;
    wire gated = held & b;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) q <= 0;
        else q <= ^data;
    always_ff @(posedge gated or negedge rst_n)
        if (!rst_n) sample <= 0;
        else sample <= q;
    for (genvar i = 0; i < 2048; i++) begin : padding
        logic src, dst;
        always_ff @(posedge a) src <= data[0];
        always_ff @(posedge b) dst <= src;
        assign pad[i] = dst;
    end
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(design)
            _, rows = self.crossings("transfer", rtl=[path])
        samples = [r for r in rows if r["dest"] == "transfer.sample"]
        self.assertEqual(len(samples), 1)
        row, = samples
        self.assertTrue(row.get("direct_capture"))
        self.assertEqual(row["category"], "VIOLATION")
        self.assertEqual(row["hold_check"]["status"], "violated")
        self.assertTrue(row["hold_check"]["trace"])
        self.assertEqual(sum(bool(r.get("direct_capture")) and "hold_check" not in r for r in rows), 2048)

        # A wider parity fan-in first runs out of steps, then crosses
        # the variable limit on retry. Both decisions must be visible.
        wider = design.replace("4095", "8191").replace("2047", "8191").replace("2048", "8192")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(wider)
            _, rows = self.crossings("transfer", rtl=[path])
        check, = [r["hold_check"] for r in rows if r["dest"] == "transfer.sample"]
        self.assertEqual(check["status"], "unproven")
        stop = check["resource_limit"]
        self.assertEqual((stop["kind"], stop["limit"]), ("variables", 8192))
        self.assertGreater(stop["budget"], check["step_limit"]["budget"])
        self.assertLess(stop["spent"], stop["budget"])
        self.assertIn("retry", check["reason"])
        self.assertIn("8192", check["reason"])
        self.assertIn("variable", check["reason"])
        self.assertIn("step", check["reason"])
        self.assertIn(str(check["step_limit"]["budget"]), check["reason"])
        self.assertIn("variable", check["limit_advice"])
        self.assertNotIn("--data-hold-", check["limit_advice"])

    def test_direct_copy_with_a_clock_gate_still_checks_the_sender(self):
        design = """
module transfer(input logic a, b, gate, por_n, clear, inject, output logic [7:0] data_b);
    logic [7:0] data_a;
    wire local_n = por_n & ~clear;
    logic held;
    always_latch if (!b) held <= gate;
    wire capture = b & held;
    always_ff @(posedge a or negedge local_n)
        if (!local_n) data_a <= 0;
        else data_a <= {data_a[6:0], inject};
    always_ff @(posedge capture) data_b <= data_a;
endmodule
"""
        sgdc = "current_design transfer\nclock -name a -domain A\nclock -name b -domain B\n"
        sgdc += "reset -name por_n -value 0 -async\n"
        for idle in (True, False):
            with self.subTest(idle=idle), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design)
                mode = "set_case_analysis -name inject -value 0\n" if idle else ""
                _, rows = self.crossings("transfer", rtl=[path], sgdc=sgdc + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["dest"] == "transfer.data_b"]
                self.assertTrue(row.get("direct_capture"), row)
                self.assertEqual(row["category"], "VIOLATION", row)
                self.assertEqual(row["hold_check"].get("reset_invariant", False), idle, row)

    def test_reset_invariant_requires_a_shared_cause_of_derived_resets(self):
        design = """
module transfer(input logic a, b, por_n, clear, sel, scan_rst_n, inject, sample,
                input logic [15:0] addr, output logic data_b);
    logic data_a, busy;
    logic mem [65536];
    wire local_n = CONTROL;
    wire aux_n = AUX;
    always_ff @(posedge a or negedge local_n)
        if (!local_n) data_a <= LOAD;
        else data_a <= busy;
    always_ff @(posedge b or negedge aux_n)
        if (!aux_n) busy <= 0;
        else busy <= data_a | inject;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name por_n -value 0 -async\n"
        quiet = "set_case_analysis -name inject -value 0\n"
        functional = "set_case_analysis -name sel -value 0\n"
        nested = "sel ? scan_rst_n : (por_n & ~clear)"
        cases = (
            ("por_n & ~clear", "por_n & clear", "0", quiet, True),
            (nested, "por_n", "0", quiet + functional, True),
            (nested, "por_n", "0", quiet, False),
            ("por_n | clear", "por_n", "0", quiet, False),
            ("por_n & ~clear", "por_n", "inject", quiet, False),
            ("por_n & ~clear", "por_n", "0", "", False),
            ("por_n & ~clear", "~por_n", "0", quiet, False),
        )
        for control, aux, load, mode, expected in cases:
            with self.subTest(control=control, aux=aux, load=load, mode=mode), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("CONTROL", control).replace("AUX", aux).replace("LOAD", load))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["dest"].startswith("transfer.mem")]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_invariant", False), expected, row)
                if expected:
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertIn("transfer.por_n", " ".join(check["assumptions"]))
                    self.assertIn("derived", check["reason"])

        # The declared reset can pulse with por_n high if an internal
        # mode changes before release. Neither local reset then asserts.
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            body = design.replace("CONTROL", "por_n & ~clear").replace("AUX", "por_n").replace("LOAD", "0")
            path.write_text(body.replace("endmodule", """
    logic q;
    always_ff @(posedge b) q <= sel;
    wire mode = q | scan_rst_n;
    wire reset_alias = por_n & mode;
endmodule"""))
            mode = base.replace("-name por_n", "-name reset_alias") + quiet + "set_case_analysis -name mode -value 1\n"
            _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
            row, = [r for r in rows if r["source"] == "transfer.data_a" and r["dest"].startswith("transfer.mem")]
            self.assertEqual(row["hold_check"]["status"], "unproven", row)

    def test_reset_invariant_closes_a_feedback_loop_across_two_resets(self):
        design = """
module transfer(input logic a, b, c, rst_n, aux_n, request, sample,
                input logic [15:0] addr, output logic data_b);
    logic data_a, first, second;
    logic mem [65536];
    always_ff @(posedge c or negedge aux_n)
        if (!aux_n) first <= 0;
        else first <= second | request;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) begin second <= INIT; data_a <= 0; end
        else begin second <= first; data_a <= second; end
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
        other = "reset -name aux_n -value 0 -async\n"
        idle = "set_case_analysis -name request -value 0\n"
        for mode, init, stable in ((other + idle, 0, True), (other, 0, False), (idle, 0, False),
                                   (other + idle, 1, False), (other.replace("-async", "-sync") + idle, 0, False)):
            with self.subTest(mode=mode, init=init), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("INIT", str(init)))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_invariant", False), stable, row)
                if stable:
                    text = " ".join(check["assumptions"])
                    for part in ("transfer.rst_n", "transfer.aux_n", "together"):
                        self.assertIn(part, text)

    def test_reset_invariant_rejects_impossible_reset_or_mode_dependent_load(self):
        design = """
module transfer(input logic a, b, rst_n, we, sample, input logic [15:0] addr, output logic data_b);
    logic data_a, mask;
    logic mem [65536];
    wire mode = !rst_n | we;
    wire aux_n = !rst_n | we;
    wire local_n = rst_n | mode;
    always_ff @(posedge a or negedge aux_n)
        if (!aux_n) mask <= 0;
        else mask <= mask;
    always_ff @(posedge a or negedge RESET)
        if (!RESET) data_a <= LOAD;
        else data_a <= NEXT;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
        frozen = "set_case_analysis -name mode -value 0\n"
        held = "set_case_analysis -name rst_n -value 0\nset_case_analysis -name we -value 0\n"
        cases = (("rst_n", "mode", "0", frozen), ("local_n", "0", "!rst_n", frozen),
                 ("rst_n", "we", "0", held),
                 ("rst_n", "0", "mask", "reset -name aux_n -value 0 -async\n"))
        for control, load, update, mode in cases:
            with self.subTest(control=control, mode=mode, load=load), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("RESET", control).replace("LOAD", load).replace("NEXT", update))
                clocks = base.split("reset -name")[0] if mode == held else base
                _, rows = self.crossings("transfer", rtl=[path], sgdc=clocks + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                self.assertEqual(row["hold_check"]["status"], "unproven", row)

    def test_reset_masked_preserves_the_warning_and_checks_all_reconverging_paths(self):
        design = """
module transfer(input logic a, b, rst_n, we, event_i, sample, bypass, output logic data_b);
    logic data_a, mask;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) mask <= 0;
        else if (we) mask <= 1;
    always_ff @(posedge a) data_a <= event_i;
    always_ff @(posedge b) if (sample) data_b <= (mask & data_a) | ALTERNATE;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        reset = "reset -name rst_n -value 0 -async\n"
        idle = "set_case_analysis -name we -value 0\n"
        for mode, alternate, blocked in ((reset + idle, "bypass", True), (reset, "bypass", False),
                                         (idle, "bypass", False), (reset + idle, "(bypass & data_a)", False)):
            with self.subTest(mode=mode, alternate=alternate), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("ALTERNATE", alternate))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("reset_masked", False), blocked, row)
                if blocked:
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertIn("transfer.rst_n", " ".join(check["assumptions"]))
                    self.assertNotIn("reset_invariant", check)

    def test_reset_invariant_cannot_start_in_a_later_mode(self):
        design = """
module transfer(input logic a, b, rst_n, we, event_i, sample, input logic [15:0] addr,
                output logic data_b);
    logic data_a;
    logic [1:0] phase;
    logic mem [65536];
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) phase <= INIT;
        else if (we) phase <= 2'b11;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else data_a <= !phase[1] & event_i;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        mode = ("current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
                "set_case_analysis -name phase[1] -value 1\n")
        for init, valid in ((0, False), (2, True)):
            for scalar in (True, False):
                with self.subTest(init=init, scalar=scalar), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp, "transfer.sv")
                    rtl, constraints = design, mode
                    if scalar:
                        rtl = rtl.replace("[1:0] phase", "phase").replace("phase[1]", "phase")
                        constraints = mode.replace("phase[1]", "phase")
                    path.write_text(rtl.replace("INIT", str(int(bool(init)) if scalar else init)))
                    _, rows = self.crossings("transfer", rtl=[path], sgdc=constraints)
                    row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                    self.assertEqual(row["hold_check"].get("reset_invariant", False), valid, row)

    def test_reset_invariant_requires_a_compatible_auxiliary_mode_reset(self):
        design = """
module transfer(input logic a, b, c, rst_n, aux_n, event_i, we, sample,
                input logic [15:0] addr, output logic data_b);
    logic data_a, phase;
    logic mem [65536];
    always_ff @(posedge c or negedge aux_n)
        if (!aux_n) phase <= INIT;
        else if (we) phase <= !phase;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else data_a <= event_i & !phase;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        mode = ("current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
                "set_case_analysis -name phase -value 1\n")
        aux = "reset -name aux_n -value 0 -async\n"
        for init, reset, valid in ((0, aux, False), (1, "", False), (1, aux, True)):
            with self.subTest(init=init, reset=reset), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("INIT", str(init)))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode + reset)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row["hold_check"]
                self.assertEqual(check.get("reset_invariant", False), valid, row)
                if valid:
                    for part in ("transfer.phase to 1", "transfer.aux_n", "transfer.rst_n", "together"):
                        self.assertIn(part, " ".join(check["assumptions"]))

    def test_max_steps_bounds_each_hold_attempt_including_optional_passes(self):
        for ceiling in (1, 64):
            for extra in ((), ("--data-hold-extra-steps", "2147483647")):
                with self.subTest(ceiling=ceiling, extra=extra):
                    _, (row,) = self.payload("run_bit", "--data-hold-max-steps", str(ceiling), *extra)
                    check = row["hold_check"]
                    self.assertEqual(check["status"], "unproven")
                    self.assertFalse(check["trace"])
                    stop = check["step_limit"]
                    self.assertEqual(stop["budget"], ceiling)
                    self.assertEqual(stop["max_steps"], ceiling)
                    self.assertLessEqual(stop["spent"], ceiling)
                    self.assertGreater(stop["spent"] + stop["requested"], ceiling)
                    self.assertNotIn("smaller --top", check["reason"])
        baseline = self.payload("run_bit")
        self.assertEqual(baseline[1][0]["hold_check"]["status"], "violated")
        for ceiling in ("16777216", "33554432", "2147483647"):
            self.assertEqual(self.payload("run_bit", "--hold-max-steps", ceiling), baseline)
        # The optional check runs only after ordinary classification identifies a direct copy.
        for ceiling, direct, expected in ((1, False, "unproven"), (128, True, "unproven"), (16384, True, "violated")):
            with self.subTest(usb=ceiling):
                _, rows = self.crossings("usb_startup", "--sgdc", STARTUP / "open.sgdc",
                                         "--data-hold-max-steps", str(ceiling), "--data-hold-direct",
                                         "usb_startup.stage1", rtl=[STARTUP / "usb_startup.sv"])
                hold, = [r["hold_check"] for r in rows if "hold_check" in r]
                self.assertEqual(hold.get("direct_diagnostic", False), direct)
                self.assertEqual(hold["status"], expected)
                if expected == "unproven":
                    self.assertEqual(hold["step_limit"]["budget"], ceiling)

    def test_focused_retry_keeps_ordinary_results_and_attempt_cap(self):
        rtl = """
module focused(input logic a, b, rst_n, send, input logic [7:0] d,
               output logic [7:0] first, second);
    run_bit u(a, b, rst_n, send, 1'b0, d, first, );
    run_bit v(a, b, rst_n, send, 1'b0, d, second, );
endmodule
"""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "focused.sv")
            path.write_text(rtl)
            for cap in (64, 16777216):
                common = ("--data-hold-max-steps", str(cap))
                baseline = self.crossings("focused", *common, rtl=[*RTL, path])
                result = self.crossings("focused", *common, "--data-hold-extra-steps", "2147483647",
                                        "--data-hold-focus", "focused.u.data_b[0]", rtl=[*RTL, path])
                self.assertEqual(result, baseline)
                by_dest = {r["dest"]: r["hold_check"] for r in result[1] if "hold_check" in r}
                self.assertEqual(set(by_dest), {"focused.u.data_b[0]", "focused.v.data_b[0]"})
                for check in by_dest.values():
                    if cap == 64:
                        self.assertEqual(check["step_limit"]["budget"], cap)
                    else:
                        self.assertEqual(check["status"], "violated")
                    self.assertNotIn("focused_retry", check)

    def test_optional_hold_effort_preserves_a_completed_check(self):
        top = "run_flush"
        extra = "--hold-extra-steps"
        self.assertEqual(self.crossings(top, extra, "500000000"), self.crossings(top))
        for args in (("0",), ("-2",), ("12ms",), ("2147483648",), ("1", extra, "2"), ()):
            with self.subTest(args=args), tempfile.TemporaryDirectory() as tmp:
                proc = subprocess.run([BINARY, "cdc", "--top", top, *RTL, "-q", extra, *args],
                                      cwd=tmp, text=True, capture_output=True, check=False)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(extra, proc.stderr + proc.stdout)

    def test_case_alias_cannot_remove_its_own_sender_or_override_reset(self):
        design = """
module transfer(input logic a, b, d, sample, rst_n, input logic [15:0] addr,
                output logic data_b, sampled);
    logic data_a, mode;
    logic mem [65536];
    wire selected = INVERT mode;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) begin mode <= 0; data_a <= 0; end
        else begin mode <= d; data_a <= mode ? data_a : d; end
    always_ff @(posedge b) if (sample) sampled <= selected;
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
        for inv, level in (("", 1), ("~", 0)):
            with self.subTest(inv=inv), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("INVERT", inv))
                _, rows = self.crossings("transfer", rtl=[path],
                                         sgdc=base + f"set_case_analysis -name selected -value {level}\n")
                row, = [r for r in rows if r["source"] == "transfer.mode" and r["dest"] == "transfer.sampled"]
                self.assertEqual(row["category"], "VIOLATION", row)
                self.assertNotEqual(row.get("hold_check", {}).get("status"), "proven", row)
                payload, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                self.assertNotIn("reset_invariant", payload["hold_check"])
                self.assertTrue(payload["hold_check"].get("source_invariant"), payload)

    def test_settled_gate_excludes_a_live_source_only_after_two_edges(self):
        design = """
module transfer(input logic a, b, c, rst_n, write, d, run, we, local_data, bypass, output logic data_b);
    logic data_a, cfg, first, second, enable, active;
    always_ff @(posedge a) data_a <= data_a && d;
    always_ff @(posedge b or negedge rst_n)
        if (!rst_n) cfg <= 1;
        else if (write) cfg <= d;
    always_ff @(posedge c or negedge rst_n)
        if (!rst_n) {active,enable,second,first} <= 0;
        else {active,enable,second,first} <= {enable,run,first,cfg};
    always_ff @(posedge b) if (we) data_b <= (!second || BYPASS) ? data_a : local_data;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
        base += "set_case_analysis -name write -value 0\n"
        for observation, bypass, expected in (("active", "0", True), ("enable", "0", False), ("active", "bypass", False)):
            with self.subTest(observation=observation, bypass=bypass), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("BYPASS", bypass))
                mode = base + f"set_case_analysis -name {observation} -value 1\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("mode_masked", False), expected, row)
                if expected:
                    self.assertIn("active", " ".join(check["assumptions"]))
                    self.assertEqual(row["category"], "VIOLATION")

    def test_mode_mask_is_distinct_from_a_constant_receiver(self):
        design = """
module transfer(input logic a, b, d, s, we, local_data, bypass, output logic data_b);
    logic data_a, sleep;
    always_ff @(posedge a) begin data_a <= d; sleep <= s; end
    wire selected = sleep;
    always_ff @(posedge b) if (we) data_b <= (selected || BYPASS) ? data_a : local_data;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        idle = "set_case_analysis -name selected -value 0\n"
        for mode, other, expected in ((idle, "0", True), ("", "0", False), (idle, "bypass", False)):
            with self.subTest(mode=mode, other=other), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("BYPASS", other))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("mode_masked", False), expected, row)
                if expected:
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertNotIn("receiver_invariant", check)
                    self.assertIn("selected", " ".join(check["assumptions"]))

    def test_receiver_retains_arbitrary_state_under_a_sleep_alias(self):
        design = """
module transfer(input logic a, b, d, s, n, bypass, output logic data_b);
    logic data_a, sleep, release_n;
    always_ff @(posedge a) begin data_a <= d; sleep <= s; release_n <= n; end
    wire sleep_i = sleep;
    wire reset_ni = release_n;
    always_ff @(posedge b or negedge reset_ni)
        if (!reset_ni) data_b <= 0;
        else if (sleep_i || BYPASS) data_b <= data_a;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        idle = "set_case_analysis -name sleep_i -value 0\n"
        released = "set_case_analysis -name reset_ni -value 1\n"
        for mode, other, expected in ((idle + released, "0", True), (idle, "0", False),
                                      (released, "0", False), (idle + released, "bypass", False)):
            with self.subTest(mode=mode, other=other), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("BYPASS", other))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("receiver_invariant", False), expected, row)
                if expected:
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertIn("any initial value", check["reason"])
                    for name in ("sleep_i", "reset_ni"):
                        self.assertIn(name, " ".join(check["assumptions"]))

    def test_receiver_held_in_reset_with_a_live_clock_control(self):
        design = """
module transfer(input logic a, b, d, reset_n, load, sample, output logic data_b);
    logic data_a, strap;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge b or negedge data_a)
        if (!data_a) strap <= 0; else strap <= sample;
    wire tck = b & strap;
    always_ff @(posedge tck or negedge reset_n)
        if (!reset_n) data_b <= LOAD;
        else if (sample) data_b <= data_a;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        for reset, load, expected in ((0, "0", True), (1, "0", False), (0, "load", False)):
            with self.subTest(reset=reset, load=load), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("LOAD", load))
                mode = base + f"set_case_analysis -name reset_n -value {reset}\n"
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and
                        r["dest"] == "transfer.data_b" and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("receiver_invariant", False), expected, row)
                if expected:
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertIn("held in asynchronous reset", check["reason"])
                    self.assertIn("reset_n", " ".join(check["assumptions"]))
                    self.assertNotIn("reset_held", check)

    def test_receiver_invariant_keeps_clear_only_crossings_visible(self):
        design = """
module transfer(input logic a, b, rst_n, we, event_i, d, output logic data_b);
    logic data_a;
    always_ff @(posedge a) data_a <= event_i;
    always_ff @(posedge b or negedge rst_n)
        if (!rst_n) data_b <= 0;
        else if (we) data_b <= d;
        else if (data_a) data_b <= UPDATE;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\n"
        reset = "reset -name rst_n -value 0 -async\n"
        idle = "set_case_analysis -name we -value 0\n"
        for mode, update, expected in ((reset + idle, "0", True), (reset, "0", False),
                                       (idle, "0", False), (reset + idle, "1", False),
                                       (reset + idle, "d", False)):
            with self.subTest(mode=mode, update=update), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("UPDATE", update))
                _, rows = self.crossings("transfer", rtl=[path], sgdc=base + mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                check = row.get("hold_check", {})
                self.assertEqual(check.get("receiver_invariant", False), expected, row)
                if expected:
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertIn("transfer.rst_n", " ".join(check["assumptions"]))
                    self.assertIn("data_b", check["reason"])
                    self.assertNotIn("reset_invariant", check)
                    self.assertNotIn("source_invariant", check)

    def test_reset_invariant_ring_does_not_consume_timed_state_slots(self):
        design = """
module transfer(input logic a, b, rst_n, request, sample,
                input logic [15:0] addr, output logic data_b);
    logic [127:0] ring;
    logic data_a;
    logic mem [65536];
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) begin ring <= '0; data_a <= 0; end
        else begin ring <= {ring[126:0], ring[127] | request}; data_a <= ring[127]; end
    always_ff @(posedge b) if (sample) mem[addr] <= data_a;
    assign data_b = mem[addr];
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nreset -name rst_n -value 0 -async\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(design)
            for disabled in (True, False):
                mode = base + ("set_case_analysis -name request -value 0\n" if disabled else "")
                _, rows = self.crossings("transfer", rtl=[path], sgdc=mode)
                row, = [r for r in rows if r["source"] == "transfer.data_a" and r["rule"] == "Ac_cdc01"]
                self.assertEqual(row["hold_check"].get("reset_invariant", False), disabled, row)

    def test_source_retention_under_a_selected_controller_state(self):
        design = """
module transfer(input logic a, b, rst_n, d, sample, input logic [1:0] next, output logic data_b);
    logic [1:0] phase;
    logic data_a;
    always_ff @(posedge a) phase <= next;
    always_ff @(posedge a or negedge rst_n)
        if (!rst_n) data_a <= 0;
        else case (phase)
            2'b10: data_a <= data_a;
            default: data_a <= d;
        endcase
    always_ff @(posedge b) if (sample) data_b <= data_a;
endmodule
"""
        base = "current_design transfer\nclock -name a -domain A\nset_case_analysis -name rst_n -value 1\n"
        high = "set_case_analysis -name phase[1] -value 1\n"
        low = "set_case_analysis -name phase[0] -value 0\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "transfer.sv")
            path.write_text(design)
            for state in (high + low, high, low, high + low.replace("value 0", "value 1")):
                with self.subTest(state=state):
                    _, (row,) = self.payload("transfer", rtl=[path], sgdc=base + state)
                    check = row["hold_check"]
                    self.assertEqual(check.get("source_invariant", False), state == high + low, row)
                    if state == high + low:
                        self.assertIn("SGDC set_case_analysis fixes transfer.phase[1] to 1.", check["assumptions"])
                        self.assertIn("SGDC set_case_analysis fixes transfer.phase[0] to 0.", check["assumptions"])

    def test_wide_unreset_receiver_needs_inactive_guard_reset(self):
        design = """
module transfer(input logic a, b, d, req, phase_d, rst_n, aux_n,
                input logic [2047:0] x, y, output logic [63:0] data_b);
    logic phase, data_a;
    wire guard_n = RESET;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge CLK or negedge guard_n)
        if (!guard_n) phase <= 0; else phase <= phase_d;
    wire [63:0] masked = phase ? x[63:0] : {64{(x < y) ^ data_a}};
    always_ff @(posedge b) if (req && phase) data_b <= masked;
endmodule
"""
        inactive = "set_case_analysis -name rst_n -value 1\n"
        aux = "set_case_analysis -name aux_n -value 1\n"
        declared = "reset -name rst_n -value 0 -async\n"
        for enable in ("req && phase", "phase"):
            for reset, clk, mode, blocked in (
                ("rst_n", "b", "", False),
                ("rst_n", "b", declared, False),
                ("rst_n", "b", aux, False),
                ("rst_n", "b", inactive, True),
                ("rst_n", "a", inactive, False),
                ("rst_n & aux_n", "b", inactive, False),
                ("rst_n & aux_n", "b", inactive + aux, True),
            ):
                with self.subTest(enable=enable, reset=reset, clock=clk, mode=mode), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp, "transfer.sv")
                    path.write_text(design.replace("req && phase", enable).replace("RESET", reset).replace("CLK", clk))
                    sgdc = "current_design transfer\nclock -name b -domain B\n" + mode
                    _, (row,) = self.payload("transfer", rtl=[path], sgdc=sgdc)
                    check = row["hold_check"]
                    self.assertEqual(check["status"] == "proven", blocked, row)
                    if blocked:
                        self.assertIn("at this edge", check["reason"])
                        self.assertIn("SGDC set_case_analysis fixes transfer.rst_n to 1.", check["assumptions"])

    def test_wide_static_slice_keeps_partitions_distinct(self):
        design = """
module transfer(input logic a, b, d, req, load,
                input logic [2:0] state_d, input logic [4095:0] x, y,
                output logic [31:0] data_b);
    logic data_a;
    logic [2:0] state_q;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge STATE_CLK) state_q <= state_d;
    wire valid = state_q == 1 || state_q == 2;
    wire done = state_q == 3 || state_q == 4 || EARLY;
    wire invalid = valid && ((x < y) ^ data_a);
    wire [2047:0][7:0] banks = {x[31:0], 16320'b0, {32{data_a}}};
    always_ff @(posedge b) begin
        if (load) data_b <= banks[INDEX +: 4];
        else if (((&data_b) | (~|data_b)) && done && req && !invalid) data_b <= y[31:0];
    end
endmodule
"""
        for idx, clk, early, blocked in (
            (2044, "b", "1'b0", True),
            (0, "b", "1'b0", False),
            (2044, "a", "1'b0", False),
            (2044, "b", "state_q == 2", False),
        ):
            with self.subTest(index=idx, clock=clk, early=early), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                src = design.replace("STATE_CLK", clk).replace("EARLY", early)
                path.write_text(src.replace("INDEX", str(idx)))
                _, (row,) = self.payload("transfer", rtl=[path])
                check = row["hold_check"]
                self.assertEqual(check["status"] == "proven", blocked, row)
                if blocked:
                    self.assertIn("at this edge", check["reason"])

    def test_wide_phase_exclusion_preserves_real_routes(self):
        # Same gate as the two flash mask banks, with an arbitrary wide live
        # data computation. Its size defeats ordinary BDD construction.
        design = """
module transfer(input logic a, b, d, req, next_phase, rst_n,
                input logic [2047:0] x, y, output logic [63:0] data_b);
    logic phase, data_a;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge PHASE_CLOCK or negedge rst_n)
        if (!rst_n) phase <= 0; else phase <= next_phase;
    wire live = (x < y) ^ data_a;
    wire [63:0] masked = phase ? x[63:0] : {64{live}};
    wire receiver = CLOCK;
    always_ff @(posedge receiver or negedge RESET)
        if (!RESET) data_b <= '0;
        else if (req && ENABLE) data_b <= DATA;
endmodule
"""
        for clk, gate, rst, guard, data, blocked in (
            ("b", "b", "rst_n", "phase", "masked", True),
            ("unreset", "b", "rst_n", "phase", "masked", True),
            ("b", "b", "rst_n", "!phase", "masked", False),
            ("a", "b", "rst_n", "phase", "masked", False),
            ("b", "b & data_a", "rst_n", "phase", "masked", False),
            ("b", "b", "(rst_n & data_a)", "phase", "masked", False),
            ("b", "b", "rst_n", "phase", "{data_a, masked[62:0]}", False),
        ):
            with self.subTest(clk=clk, gate=gate, rst=rst, guard=guard, data=data), tempfile.TemporaryDirectory() as tmp:
                src = design.replace("PHASE_CLOCK", clk).replace("CLOCK", gate).replace("RESET", rst)
                if clk == "unreset":
                    src = src.replace("unreset or negedge rst_n", "b").replace("if (!rst_n) phase <= 0; else ", "")
                path = Path(tmp, "transfer.sv")
                path.write_text(src.replace("ENABLE", guard).replace("DATA", data))
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (r for r in rows if r["source"] == "transfer.data_a" and r["dest"] == "transfer.data_b")
                self.assertEqual(row.get("hold_check", {}).get("status") == "proven", blocked, row)
                if blocked:
                    self.assertEqual((row["category"], row["sync_type"]), ("INFO", "none"))
                    self.assertIn("at this edge", row["hold_check"]["reason"])

    def test_wide_guards_do_not_share_sender_proofs(self):
        design = """
module transfer(input logic a, b, d, e, f, req, next_phase,
                input logic [2047:0] x, y, output logic [63:0] data_b);
    logic phase, first, second, third;
    always_ff @(posedge a) begin first <= d; second <= e; third <= f; end
    always_ff @(posedge b) phase <= next_phase;
    wire live = (x < y) ^ BLOCKED ^ third;
    wire [63:0] masked = phase ? {64{OPEN}} : {64{live}};
    always_ff @(posedge b) if (req && phase) data_b <= masked;
endmodule
"""
        for blocked, active in (("first", "second"), ("second", "first")):
            with self.subTest(blocked=blocked), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("BLOCKED", blocked).replace("OPEN", active))
                _, rows = self.crossings("transfer", rtl=[path])
                states = {r["source"]: r["hold_check"]["status"] for r in rows if r["dest"] == "transfer.data_b"}
                self.assertEqual(states["transfer." + blocked], "proven")
                self.assertEqual(states["transfer.third"], "proven")
                self.assertEqual(states["transfer." + active], "violated")

    def test_wide_guard_keeps_opaque_dependencies_for_each_sender(self):
        design = """
module transfer(input logic a, b, d, e, next_phase, rst_n, enable,
                input logic [2047:0] x, y, output logic [63:0] data_b);
    logic first, second, phase;
    always_ff @(posedge a) begin first <= d; second <= e; end
    always_ff @(posedge b or negedge rst_n)
        if (!rst_n) phase <= 0; else phase <= next_phase;
    wire [63:0] shared = {x[62:0], second} ** y[31:0];
    wire [63:0] hidden = (shared ^ x[127:64]) ** x[31:0];
    wire live = (x < y) ^ first;
    wire [63:0] masked = phase ? hidden : {64{live}};
    always_ff @(posedge b RESET)
        if (CLEAR) data_b <= '0;
        else if (enable && phase) data_b <= masked;
endmodule
"""
        for reset in (True, False):
            with self.subTest(reset=reset), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                src = design.replace("RESET", "or negedge rst_n" if reset else "")
                path.write_text(src.replace("CLEAR", "!rst_n" if reset else "1'b0"))
                _, rows = self.crossings("transfer", rtl=[path])
                states = {r["source"]: r["hold_check"]["status"] for r in rows if r["dest"] == "transfer.data_b"}
                self.assertNotEqual(states["transfer.second"], "proven")
                self.assertEqual(states["transfer.first"] == "proven", reset)

    def test_async_control_cut_follows_latched_data(self):
        design = """
module transfer(input logic a, b, d, por_n, free_data, sel, output logic sample);
    logic q, latched;
    always_ff @(posedge a) q <= d;
    wire local_n = sel ? por_n : q;
    always_latch if (sel) latched <= DIN;
    always_ff @(posedge b or negedge local_n)
        if (!local_n) sample <= 0;
        else sample <= latched;
endmodule
"""
        for src, cut in (("free_data", True), ("q", False)):
            with self.subTest(src=src), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("DIN", src))
                _, rows = self.crossings("transfer", rtl=[path])
                row, = [r for r in rows if r["source"] == "transfer.q" and r["dest"] == "transfer.sample"]
                self.assertEqual(row["hold_check"]["status"], "unproven")
                self.assertEqual(row["hold_check"].get("async_control_cut", False), cut)

    def test_async_control_cut_requires_every_lane_and_an_independent_clock(self):
        design = """
module transfer(input logic a, b, d, por_n, free_data, sel, output logic [1:0] sample);
    logic q;
    always_ff @(posedge a) q <= d;
    wire local_n = sel ? por_n : q;
    logic gate;
    always_latch if (!b) gate <= ENABLE;
    wire clk = CLOCK;
    always_ff @(posedge clk or negedge local_n)
        if (!local_n) sample <= RESET;
        else sample <= DATA;
endmodule
"""
        # The async load, data and clock each get a separate bypass control.
        for clock, enable, reset, data, expected in (
            ("b", "free_data", "'0", "{free_data, !free_data}", True),
            ("b", "free_data", "'1", "{free_data, !free_data}", True),
            ("b", "free_data", "'0", "{free_data, q}", False),
            ("b", "free_data", "{q, 1'b0}", "{free_data, !free_data}", False),
            ("sel ? (b & gate) : a", "free_data", "'0", "{free_data, !free_data}", True),
            ("sel ? (b & gate) : a", "q", "'0", "{free_data, !free_data}", False),
            ("b & q", "free_data", "'0", "{free_data, !free_data}", False),
        ):
            with self.subTest(clock=clock, enable=enable, reset=reset, data=data), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                rtl = design.replace("CLOCK", clock).replace("RESET", reset).replace("DATA", data)
                path.write_text(rtl.replace("ENABLE", enable))
                _, rows = self.crossings("transfer", rtl=[path])
                row, = [r for r in rows if r["source"] == "transfer.q" and r["dest"] == "transfer.sample"]
                self.assertEqual(row["category"], "VIOLATION", row)
                check = row["hold_check"]
                self.assertEqual(check["status"], "unproven", row)
                self.assertEqual(check.get("async_control_cut", False), expected, row)

    def test_masked_data_keeps_asynchronous_control_paths(self):
        design = """
module transfer(input logic a, b, d, req, next_phase, pin, arst_n,
                input logic [4095:0] x, y, output logic [63:0] data_b);
    logic data_a, phase, strap;
    always_ff @(posedge a) data_a <= d;
    STRAP
    always_ff @(EVENT) CLEAR phase <= next_phase;
    wire live = LIVE;
    wire [63:0] selected = phase ? x[63:0] : {64{live}};
    always_ff @(EVENT) RESET if (req && phase) data_b <= selected;
endmodule
"""
        # A reset can move a strap between clock edges. Ordinary data cannot.
        sources = (
            ("always_ff @(posedge b or negedge data_a) if (!data_a) strap <= 0; else strap <= pin;", True),
            (("logic first; always_ff @(posedge b or negedge data_a) if (!data_a) first <= 0; else first <= pin; "
             "always_ff @(posedge b or negedge first) if (!first) strap <= 0; else strap <= pin;"), True),
            ("always_ff @(posedge b or negedge arst_n) if (!arst_n) strap <= data_a; else strap <= pin;", True),
            ("always_ff @(posedge b or negedge arst_n) if (!arst_n) strap <= 0; else strap <= data_a;", False),
        )
        for live in ("data_a", "(x < y) ^ data_a"):
            for strap, affected in sources:
                for via_clock in (False, True):
                    with self.subTest(live=live, strap=strap, clock=via_clock), tempfile.TemporaryDirectory() as tmp:
                        src = design.replace("STRAP", strap).replace("LIVE", live)
                        src = src.replace("EVENT", "negedge strap" if via_clock else "posedge b or negedge strap")
                        src = src.replace("CLEAR", "" if via_clock else "if (!strap) phase <= 0; else")
                        src = src.replace("RESET", "" if via_clock else "if (!strap) data_b <= '0; else")
                        path = Path(tmp, "transfer.sv")
                        path.write_text(src)
                        _, rows = self.crossings("transfer", rtl=[path])
                        row, = (r for r in rows if r["source"] == "transfer.data_a" and r["dest"] == "transfer.data_b")
                        self.assertEqual(row.get("hold_check", {}).get("status") == "proven", not affected, row)

    def test_wide_multibit_fsm_guard_exclusion(self):
        design = """
module transfer(input logic a, b, d, kmac_done, rst_n,
                input logic [2:0] next_state,
                input logic [4095:0] x, y,
                output logic [63:0] data_b);
    logic data_a, invalid_q;
    logic [2:0] state_q;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge STATE_CLK or negedge rst_n)
        if (!rst_n) state_q <= 3'd0; else state_q <= next_state;
    wire valid = (state_q == 3'd1) || (state_q == 3'd2);
    wire done = (state_q == 3'd3 && kmac_done) || (state_q == 3'd4) || EARLY;
    wire invalid_d = valid ? ((x < y) ^ data_a) : invalid_q;
    always_ff @(posedge b or negedge rst_n)
        if (!rst_n) invalid_q <= 1'b0; else invalid_q <= invalid_d;
    always_ff @(posedge b RESET)
        if (CLEAR) data_b <= '0;
        else if (done) data_b <= invalid_d ? x[63:0] : y[63:0];
endmodule
"""
        for state_clk, early, reset, blocked in (
            ("b", "1'b0", True, True),
            ("b", "(state_q == 3'd2 && kmac_done)", True, False),
            ("a", "1'b0", True, False),
            ("b", "1'b0", False, False),
        ):
            with self.subTest(state_clk=state_clk, early=early, reset=reset), tempfile.TemporaryDirectory() as tmp:
                src = design.replace("STATE_CLK", state_clk).replace("EARLY", early)
                src = src.replace("RESET", "or negedge rst_n" if reset else "")
                src = src.replace("CLEAR", "!rst_n" if reset else "1'b0")
                path = Path(tmp, "transfer.sv")
                path.write_text(src)
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (r for r in rows if r["source"] == "transfer.data_a" and r["dest"] == "transfer.data_b")
                self.assertEqual(row.get("hold_check", {}).get("status") == "proven", blocked, row)
                if blocked:
                    self.assertEqual((row["category"], row["sync_type"]), ("INFO", "none"))
                    self.assertIn("at this edge", row["hold_check"]["reason"])

    def test_wide_nested_mux_phase_guard_exclusion(self):
        design = """
module transfer(input logic clk_a, clk_b, rst_n, d, load_in,
                input logic [1:0] next_phase,
                input logic [4095:0] x, y,
                output logic [7:0] shift_q);
    logic cfg_q;
    logic [1:0] phase_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) cfg_q <= 1'b0; else cfg_q <= d;
    always_ff @(posedge PHASE_CLK or negedge rst_n)
        if (!rst_n) phase_q <= 2'd0; else phase_q <= next_phase;
    wire pkt_start = (phase_q == 2'd1) && ((x < y) ^ cfg_q);
    wire bit_strobe = (phase_q == 2'd2) || OVERLAP;
    logic [7:0] shift_d;
    always_comb begin
        shift_d = shift_q;
        if (pkt_start) begin
            // Unrelated counter update in the same block leaves shift_d unchanged.
        end else if (bit_strobe) begin
            shift_d = {load_in, shift_q[7:1]};
        end
    end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) shift_q <= 8'd0; else shift_q <= shift_d;
endmodule
"""
        # An inherited default is one read. Explicit assignments in two
        # separate branches can observe different copies of an outside bus.
        for phase_clk, overlap, hold, write, blocked in (
            ("clk_b", "1'b0", "shift_q", "", True),
            ("clk_b", "(phase_q == 2'd1)", "shift_q", "", False),
            ("clk_a", "1'b0", "shift_q", "", False),
            ("clk_b", "1'b0", "x[7:0]", "", True),
            ("clk_b", "(phase_q == 2'd1)", "x[7:0]", "", False),
            ("clk_b", "1'b0", "x[7:0]", "first", False),
            ("clk_b", "1'b0", "x[7:0]", "last", False),
            ("clk_b", "1'b0", "{8{cfg_q}}", "", False),
        ):
            with self.subTest(clock=phase_clk, hold=hold, write=write), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                src = design.replace("PHASE_CLK", phase_clk).replace("OVERLAP", overlap)
                src = src.replace("shift_d = shift_q;", f"shift_d = {hold};")
                if write == "first":
                    src = src.replace("if (pkt_start) begin", f"if (pkt_start) begin shift_d = {hold};")
                if write == "last":
                    src = src.replace("end\n    end\n", f"end else shift_d = {hold};\n    end\n")
                self.assertEqual(src.count(f"shift_d = {hold};"), 2 if write else 1)
                path.write_text(src)
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (
                    r
                    for r in rows
                    if r["source"] == "transfer.cfg_q" and r["dest"] == "transfer.shift_q" and r.get("hold_check")
                )
                self.assertEqual(row["hold_check"]["status"] == "proven", blocked, row)
                if blocked:
                    self.assertEqual((row["category"], row["sync_type"]), ("INFO", "none"))
                    self.assertIn("at this edge", row["hold_check"]["reason"])

    def test_wide_cutpoint_muxed_op_exclusion(self):
        design = """
module transfer(input logic clk_a, clk_b, rst_n,
                input logic d, req_xbar, arb_in, sw_in, hw_in, prog_ack,
                input logic [2:0] phy_st_in,
                input logic [4095:0] x, y,
                output logic rd_cnt_q);
    logic timer_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) timer_q <= 1'b0; else timer_q <= d;
    logic arb_q, sw_op_q, hw_op_q, prog_ack_q;
    logic [2:0] phy_st_q;
    always_ff @(posedge OP_CLK or negedge rst_n) begin
        if (!rst_n) begin
            arb_q <= 1'b0; sw_op_q <= 1'b0; hw_op_q <= 1'b0; prog_ack_q <= 1'b0; phy_st_q <= 3'd0;
        end else begin
            arb_q <= arb_in; sw_op_q <= sw_in; hw_op_q <= hw_in; prog_ack_q <= prog_ack; phy_st_q <= phy_st_in;
        end
    end
    wire muxed_op = arb_q ? hw_op_q : sw_op_q;
    wire rd_op = !muxed_op;
    wire prog_op = muxed_op || OVERLAP;
    wire big_cmp = (x < y);
    wire rd_o = req_xbar & rd_op & big_cmp;
    wire prog_o = req_xbar & prog_op & big_cmp;
    wire req_o = rd_o | prog_o;
    logic ctrl_rsp_vld;
    always_comb begin
        ctrl_rsp_vld = 1'b0;
        if (phy_st_q == 3'd0) begin
            if (timer_q) ctrl_rsp_vld = 1'b0;
            else if (req_o && rd_o) ctrl_rsp_vld = 1'b0;
            else if (req_o && prog_o) ctrl_rsp_vld = prog_ack_q;
        end else if (phy_st_q == 3'd2) begin
            ctrl_rsp_vld = prog_ack_q;
        end
    end
    wire rd_done = ctrl_rsp_vld & rd_o;
    always_ff @(posedge clk_b RESET)
        if (CLEAR) rd_cnt_q <= 1'b0;
        else if (rd_done) rd_cnt_q <= ~rd_cnt_q;
endmodule
"""
        for op_clk, overlap, reset, blocked in (
            ("clk_b", "1'b0", True, True),
            ("clk_b", "1'b1", True, False),
            ("clk_a", "1'b0", True, False),
            ("clk_b", "1'b0", False, False),
        ):
            with self.subTest(op_clk=op_clk, overlap=overlap, reset=reset), tempfile.TemporaryDirectory() as tmp:
                src = design.replace("OP_CLK", op_clk).replace("OVERLAP", overlap)
                src = src.replace("RESET", "or negedge rst_n" if reset else "")
                src = src.replace("CLEAR", "!rst_n" if reset else "1'b0")
                path = Path(tmp, "transfer.sv")
                path.write_text(src)
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (r for r in rows if r["source"] == "transfer.timer_q" and r["dest"] == "transfer.rd_cnt_q")
                self.assertEqual(row.get("hold_check", {}).get("status") == "proven", blocked, row)

    def test_wide_local_decode_survives_unrelated_guards(self):
        # The 32 local flags outnumber the exact guard slots. The wider
        # comparator also exceeds the budget for a second full traversal.
        design = """
module transfer(input logic a, b, d, arb, hw, sw,
                input logic [WIDTH:0] x, y, output logic data_b);
    logic data_a, arb_q, hw_q, sw_q;
    logic [31:0] flags;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge b) flags <= x[31:0];
    always_ff @(posedge OP_CLK) begin
        arb_q <= arb; hw_q <= hw; sw_q <= sw;
    end
    wire op = arb_q ? (hw_q ^ (^flags)) : sw_q;
    wire rd = ((&flags) | (~|flags)) & !op;
    wire prog = op || OVERLAP;
    wire rsp = data_a & prog;
    always_ff @(posedge b) data_b <= rd & ((x < y) | rsp);
endmodule
"""
        self.check_wide_decode(design)

    def test_wide_opcode_guard_behind_enable_chains(self):
        # The counter write and memory request require disjoint opcodes.
        # Nearby flags can fill every guard slot before the decoder is visited.
        design = """
module transfer(input logic a, b, d, input logic [WIDTH:0] x, y, output logic data_b);
    logic [6:0] op;
    logic [127:0] flags;
    logic data_a;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge OP_CLK) op <= y[6:0];
    always_ff @(posedge b) flags <= x[127:0];
    wire load = (op == 7'h03);
    wire store = (op == 7'h23);
    wire access = !load && !store;
    wire csr_write = (access || OVERLAP) & y[12] & y[13] & y[14] & y[15] & y[16];
    wire mem_request = (load || store) & y[32] & y[33] & y[34] & y[35] & y[36];
    wire issue = data_a & mem_request;
    always_ff @(posedge b) data_b <= csr_write & (issue | (x < y)) & ((&flags) | (~|flags));
endmodule
"""
        self.check_wide_decode(design)
        wide = (design.replace("output logic data_b", "output logic [31:0] data_b")
                .replace("data_b <= csr_write", "data_b <= {32{csr_write")
                .replace("(~|flags));", "(~|flags))}};"))
        self.check_wide_decode(wide, widths=(12000,))

    def test_wide_mux_selector_preserves_branch_correlation(self):
        # Both arms can read data_a. Only a settled selector aligns the two muxes.
        design = """
module transfer(input logic a, b, d, arb, hw, sw, st,
                input logic [WIDTH:0] x, y, output logic data_b);
    logic data_a, arb_q, hw_q, sw_q, st_q;
    logic [31:0] flags;
    always_ff @(posedge a) data_a <= d;
    always_ff @(posedge b) flags <= x[31:0];
    always_ff @(posedge OP_CLK) st_q <= st;
    always_ff @(posedge b) begin
        arb_q <= arb; hw_q <= hw; sw_q <= sw;
    end
    wire op = arb_q ? (hw_q ^ (^flags)) : sw_q;
    wire done = st_q ? (data_a & op) : (data_a & !op);
    wire err = st_q ? !op : (op || OVERLAP);
    always_ff @(posedge b) data_b <= (err & done) | (x < y);
endmodule
"""
        self.check_wide_decode(design)

    def check_wide_decode(self, design, widths=(4096, 8192)):
        for width in widths:
            for clk, overlap, blocked in (("b", 0, True), ("b", 1, False), ("a", 0, False)):
                with self.subTest(width=width, clock=clk, overlap=overlap), tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp, "transfer.sv")
                    src = design.replace("WIDTH", str(width - 1)).replace("OP_CLK", clk)
                    path.write_text(src.replace("OVERLAP", f"1'b{overlap}"))
                    _, (row,) = self.payload("transfer", rtl=[path])
                    check = row["hold_check"]
                    self.assertEqual(check["status"] == "proven", blocked, row)
                    if blocked:
                        self.assertIn("at this edge", check["reason"])

    def test_wide_pinflip_copies_may_arrive_separately(self):
        design = """
module transfer(input logic clk_a, clk_b, rst_n, d, raw_dp, raw_dn, oe_in,
                output logic se0_q);
    logic pinflip_q, dp_q, dn_q, oe_q;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) pinflip_q <= 1'b0; else pinflip_q <= d;
    always_ff @(posedge SYNC_CLK or negedge rst_n) begin
        if (!rst_n) begin dp_q <= 1'b0; dn_q <= 1'b0; oe_q <= 1'b0; end
        else begin dp_q <= raw_dp; dn_q <= raw_dn; oe_q <= oe_in; end
    end
    wire src_dp = USE_PI ? raw_dp : dp_q;
    wire src_dn = USE_PI ? raw_dn : dn_q;
    wire usb_dp = pinflip_q ? src_dn : src_dp;
    wire usb_dn = pinflip_q ? src_dp : src_dn;
    wire line_se0 = (usb_dp == 1'b0) & (usb_dn == ASYM) & (oe_q == 1'b0);
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) se0_q <= 1'b0; else se0_q <= line_se0;
endmodule
"""
        # With dp=0, dn=1 and oe=0 both coherent choices give SE0=0.
        # Old select at the DP mux and new at the DN mux give SE0=1.
        for sync_clk, use_pi, asym, combined_reset in (
            ("clk_b", "1'b0", "1'b0", False),
            ("clk_b", "1'b0", "1'b1", False),
            ("clk_b", "1'b1", "1'b0", False),
            ("clk_a", "1'b0", "1'b0", False),
            ("clk_a", "1'b0", "1'b0", True),
            ("clk_b", "1'b1", "1'b0", True),
        ):
            with self.subTest(clock=sync_clk, pi=use_pi, reset=combined_reset), tempfile.TemporaryDirectory() as tmp:
                src = design.replace("SYNC_CLK", sync_clk).replace("USE_PI", use_pi).replace("ASYM", asym)
                if combined_reset:
                    # A reset expression cannot turn each of its inputs into a local guard.
                    src = src.replace("always_ff @(posedge clk_b or negedge rst_n)\n        if (!rst_n) se0_q",
                                      "wire r_n = rst_n | src_dp | src_dn | oe_q;\n"
                                      "    always_ff @(posedge clk_b or negedge r_n)\n        if (!r_n) se0_q")
                    self.assertIn("negedge r_n", src)
                path = Path(tmp, "transfer.sv")
                path.write_text(src)
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (r for r in rows if r["source"] == "transfer.pinflip_q" and r["dest"] == "transfer.se0_q")
                self.assertNotEqual(row["category"], "INFO")
                self.assertNotEqual(row["hold_check"]["status"], "proven")

    def test_masked_read_with_an_opaque_alternative(self):
        design = """
module transfer(input logic a, b, x, y, d, next_phase, output logic data_b);
    logic data_a, phase, upstream;
    always_ff @(posedge a) begin
        data_a <= d;
        upstream <= next_phase;
    end
    always_ff @(posedge b) phase <= next_phase;
    wire aux = OTHER ** y;
    wire event_in = GUARD ? (data_a && x) : aux;
    always_ff @(posedge b) data_b <= !GUARD && event_in;
endmodule
"""
        for guard, other, blocked in (("phase", "x", True), ("phase", "data_a", False),
                                      ("upstream", "x", False), ("next_phase", "x", False)):
            with self.subTest(guard=guard, other=other), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "capture.sv")
                path.write_text(design.replace("GUARD", guard).replace("OTHER", other))
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (r for r in rows if r["dest"] == "transfer.data_b" and r["source"] == "transfer.data_a")
                self.assertEqual(row.get("hold_check", {}).get("status") == "proven", blocked, row)
                if blocked:
                    self.assertIn("through an enabled path", row["hold_check"]["reason"])

    def test_controls_must_block_every_bit(self):
        design = """
module transfer(input logic clk_a, clk_b, d, x, y, send, output logic [1:0] data_b);
    logic data_a, active;
    always_ff @(posedge clk_a) data_a <= d;
    always_ff @(posedge clk_b) active <= send;
    wire valid = active ? data_a ^ x : y;
    always_ff @(posedge clk_b) data_b <= {valid && !active, valid && GUARD};
endmodule
"""
        for guard, status in (("!active", "proven"), ("active", "violated")):
            with self.subTest(guard=guard), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "capture.sv")
                path.write_text(design.replace("GUARD", guard))
                code, (row,) = self.payload("transfer", rtl=[path])
                self.assertEqual(row["hold_check"]["status"], status)
                self.assertEqual(code, int(status == "violated"))
                if status == "proven":
                    self.assertIn("through an enabled path", row["hold_check"]["reason"])
                    self.assertEqual(row["hold_check"].get("path_exclusion"), "guard_blocked")
                    self.assertEqual(row["hold_check"]["assumptions"], [])
                else:
                    self.assertNotIn("path_exclusion", row["hold_check"])

    def test_same_capture_distinct_payloads(self):
        drivers = """
    logic data_a_sel, data_a_masked, data_a_raw;
    always_ff @(posedge clk_a) begin
        data_a_sel <= d[1]; data_a_masked <= d[2]; data_a_raw <= d[3];
    end
"""
        for opaque in (False, True):
            for reverse in (False, True):
                with self.subTest(opaque=opaque, reverse=reverse), tempfile.TemporaryDirectory() as tmp:
                    extra = "wire v; xor g(v, data_a_raw, data_a_masked);" if opaque else ""
                    low = "v" if opaque else "data_a_masked & 1'b0"
                    # Separate the held word and the changing selector across the mask boundary.
                    parts = ["data_a[5:0]", low, "57'b0", "data_a_sel ? d[0] : d[4]"]
                    if reverse:
                        parts.reverse()
                    rtl = self.task_capture("send && ready", drivers + extra,
                                            "data_b <= {" + ", ".join(parts) + "}", width=65)
                    path = Path(tmp, "reuse.sv")
                    path.write_text(rtl)
                    code, rows = self.payload("transfer", rtl=[path])
                    self.assertEqual(code, 4 if opaque else 1)
                    expected = {"data_a": ("proven", "VIOLATION" if opaque else "INFO"),
                                "data_a_sel": ("violated", "VIOLATION")}
                    if opaque:
                        expected.update(data_a_raw=("unproven", "VIOLATION"),
                                        data_a_masked=("unproven", "VIOLATION"))
                    self.assertCountEqual([(r["source"].split(".")[-1],
                                            (r["hold_check"]["status"], r["category"])) for r in rows],
                                          list(expected.items()))

    def test_unused_payload_must_not_drive_a_clock_mux_gate(self):
        design = """
module transfer(input logic clk_a, clk_b, scan_clk, scan, en, input logic [2:0] d,
                input logic [7:0] live, output logic data_b);
    logic [2:0] data_a;
    always_ff @(posedge clk_a) data_a <= d;
    logic first, gate;
    always_latch if (!scan_clk) first = ENABLE;
    wire mid = scan_clk & first;
    always_latch if (!mid) gate = SECOND;
    wire receive_clk = scan ? (mid & gate) : clk_b;
    wire [7:0] mask = MASK;
    always_ff @(posedge receive_clk) data_b <= mask[data_a];
endmodule"""
        for enable, second, mask, unused in (
            ("en", "en", "'0", True),
            ("data_a[0]", "en", "'0", False),
            ("en", "data_a[1]", "'0", False),
            ("en", "en", "live", False),
        ):
            with self.subTest(enable=enable, second=second, mask=mask), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp, "transfer.sv")
                path.write_text(design.replace("ENABLE", enable).replace("SECOND", second).replace("MASK", mask))
                _, rows = self.crossings("transfer", rtl=[path])
                row, = (r for r in rows if r["source"] == "transfer.data_a" and r["dest"] == "transfer.data_b"
                        and r["rule"] == "Ac_cdc01")
                self.assertEqual(row["category"], "INFO" if unused else "VIOLATION")
                if unused:
                    self.assertEqual(row["hold_check"]["status"], "proven")
                    self.assertTrue(row["hold_check"]["reason"].startswith("No bit of "))

    def test_capture_without_a_condition_is_not_judged(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = subprocess.run([BINARY, "cdc", "--top", "plain_unnamed_reset", *RTL, "--format", "json",
                                   "-o", tmp, "-q"], capture_output=True, check=False)
            self.assertIn(proc.returncode, range(255), proc.stderr)
            rows = json.loads(Path(tmp, "cdc_report.json").read_text())["crossings"]
        self.assertEqual([(r["category"], "hold_check" in r) for r in rows], [("VIOLATION", False)])

    def test_large_design_is_searched_as_far_as_possible(self):
        # A word that needs more variables than the search has. The bank next to it is too large to model.
        bank = [f"held_a{i}" for i in range(512)]
        text = """
module big_rx (input logic clk, en, input logic [31:0] d, output logic [31:0] data_b);
    always_ff @(posedge clk) if (en) data_b <= d;
endmodule

module big (input logic clk_a, clk_b, rst_n, send, input logic [15:0] at, input logic [5119:0] d,
            output logic [5119:0] q, output logic [31:0] q0, q1);
    logic req, req_s, ack, ack_s;
    logic [5119:0] data_a, data_b;
    logic [31:0] BANK;
    hold_sync2 u_ack (.clk(clk_a), .rst_n, .d(ack), .q(ack_s));
    hold_sync2 u_req (.clk(clk_b), .rst_n, .d(req), .q(req_s));
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin req <= 1'b0; data_a <= '0; end
        else if (send && req == ack_s) begin req <= ~req; data_a <= d; end
    always_ff @(posedge clk_a)
        case (at)
            ARMS
            default: ;
        endcase
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin ack <= 1'b0; data_b <= '0; end
        else if (req_s != ack) begin ack <= req_s; data_b <= data_a; end
    big_rx u_0 (.clk(clk_b), .en(req_s != ack), .d(held_a0), .data_b(q0));
    big_rx u_1 (.clk(clk_b), .en(req_s != ack), .d(held_a1), .data_b(q1));
    assign q = data_b;
endmodule
""".replace("BANK", ", ".join(bank)).replace("ARMS", " ".join(f"{i}: {x} <= d[31:0];" for i, x in enumerate(bank)))
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "big.sv").write_text(text)
            _, rows = self.payload("big", rtl=[*RTL, Path(tmp, "big.sv")])
        self.assertEqual({r["source"]: r["hold_check"]["reason"] for r in rows}, {
            "big.data_a": "data_a cannot change between the last clk_b edge before a capture and the capture.",
            "big.held_a0": "The transfer depends on a block that is too large (held_a0).",
            "big.held_a1": "The transfer depends on a block that is too large (held_a1)."})

    def test_every_report_shows_the_verdict(self):
        for top, verdict in (("run_request_clear", "violated"), ("held_4phase", "proven")):
            with self.subTest(top=top), tempfile.TemporaryDirectory() as tmp:
                subprocess.run([BINARY, "cdc", "--top", top, *RTL, "--format", "all", "--emit-sva", "a.sva",
                                "-o", "out", "-q"], cwd=tmp, check=True, capture_output=True)
                text = {f: Path(tmp, f).read_text() for f in (
                    "out/cdc_report.json", "out/cdc_report.md", "out/cdc_report.html", "out/cdc_constraints.sdc",
                    "a.sva")}
                hold, = (c["hold_check"] for c in json.loads(text["out/cdc_report.json"])["crossings"]
                         if "hold_check" in c)
                self.assertEqual(hold["status"], verdict)
                self.assertIn("## Data-hold evidence", text["out/cdc_report.md"])
                if verdict == "proven":
                    self.assertIn("| Capture interval proven | 1 |", text["out/cdc_report.md"])
                self.assertIn(f"- Data-hold: {verdict}. ", text["out/cdc_report.md"])
                self.assertIn(f"// Data-hold : {verdict}. {hold['reason']}", text["a.sva"])
                self.assertEqual("data-hold not verified" in text["out/cdc_constraints.sdc"], verdict == "violated")
                for step in hold["trace"]:
                    self.assertIn(f". {step}\n", text["out/cdc_report.md"])
                # The page carries the JSON, and its script writes the verdict from there.
                page = re.split(r'<script id="report-data".*?</script>', text["out/cdc_report.html"], flags=re.DOTALL)
                self.assertEqual(len(page), 2)
                for code in ("'Data-hold ' + hold.status", "crossing.hold_check", "hold.reason", "hold.assumptions", "hold?.trace"):
                    self.assertIn(code, page[1])

    def test_sva_file_asserts_nothing_for_a_row_without_a_crossing(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([BINARY, "cdc", "--top", "held_other_entry", *RTL, "--emit-sva", "a.sva", "--dump-graph",
                            "a.dot", "-o", "out", "-q"], cwd=tmp, check=True, capture_output=True)
            self.assertIn('label="no path"', Path(tmp, "a.dot").read_text())
            text = Path(tmp, "a.sva").read_text()
            self.assertIn("// CDC path  : excluded. No bit of data_a reaches data_b.\n", text)
            self.assertIn("\n// INFO: no assertion for this record.\n", text)
            self.assertNotIn("review manually", text)


if __name__ == "__main__":
    unittest.main()
