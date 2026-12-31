"""Keep CDC control checks independent of mailbox data-hold and delivery."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
BENCH = Path(__file__).resolve().parents[1] / "bench/agent_review"
sys.path.insert(0, str(BENCH / "progress"))
import acceptance_modes
from liveness import design as repaired
from return_ready import design as return_design
from source_handshake import design as source_design

LOCAL = (BENCH / "receiver.sgdc").read_text()
PROGRESS = (BENCH / "progress.yaml").read_text()
RETURN = (BENCH / "return.yaml").read_text()
SOURCE = (BENCH / "source.yaml").read_text()
CLOCKS = LOCAL.split("input -name")[0]


def mailbox(top):
    return (BENCH / "rtl" / f"{top}.sv").read_text()


class MailboxControls(unittest.TestCase):
    def report(self, top, *, rtl=None, sgdc=LOCAL, extended=True, extra=(), contract=None):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "design.sv").write_text(rtl or repaired(top))
            (root / "ports.sgdc").write_text(f"current_design {top}\n" + sgdc)
            (root / "check.yaml").write_text(contract or (BENCH / "delivery.yaml").read_text())
            cmd = [BIN, "cdc", "design.sv", "--top", top, "--sgdc", "ports.sgdc",
                   "--data-delivery", "check.yaml", "--format", "all", "-o", ".", "-q", *extra]
            if extended:
                cmd.append("--extended-checks")
            proc = subprocess.run(cmd, cwd=root, capture_output=True, text=True, timeout=30)
            self.assertIn(proc.returncode, range(255), proc.stderr)
            report = json.loads((root / "cdc_report.json").read_text())
            self.assertEqual(proc.returncode, min(254, report["summary"]["violations"]))
            return report["crossings"], (root / "cdc_report.md").read_text()

    def check(self, top="birch", **kwargs):
        rows, _ = self.report(top, **kwargs)
        signal = {"birch": "payload", "dune": "published", "cedar": "data_reg"}[top]
        data, = [r for r in rows if r["source"] == f"{top}.{signal}" and r["dest"] == f"{top}.result"
                 and "hold_check" in r]
        delivery, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
        return data, delivery, rows

    def progress(self, top="birch", contract=PROGRESS, **kwargs):
        rows, md = self.report(top, contract=contract, **kwargs)
        safety, = [r["delivery_check"] for r in rows if r["rule"] == "Data_delivery"]
        row, = [r for r in rows if r["rule"] == "Data_progress"]
        self.assertNotIn("delivery_check", row)
        self.assertIn("Data progress", md)
        check = row["progress_check"]
        self.assertEqual(row["category"], {"proven": "INFO", "violated": "VIOLATION",
                                           "unsupported": "CAUTION", "unproven": "CAUTION"}[check["status"]])
        self.assertEqual(len({r["id"] for r in rows}), len(rows))
        return check, safety

    def source_checks(self, rtl, contract=SOURCE, **kwargs):
        rows, md = self.report("birch", contract=contract, rtl=rtl, **kwargs)
        checks = []
        for rule in ("ready", "accept"):
            row, = [r for r in rows if r["rule"] == f"Data_{rule}"]
            check = row[f"{rule}_check"]
            self.assertEqual(row["category"], {"proven": "INFO", "violated": "VIOLATION",
                                               "unsupported": "CAUTION", "unproven": "CAUTION"}[check["status"]])
            self.assertIn(f"Data {rule}", md)
            for step in check["trace"]:
                self.assertEqual(step["pending"], bool(step["expected"]))
                if step["edge"] == "D":
                    self.assertFalse(step["offer"] or step["ready"] or step["accept"])
            checks.append(check)
        return checks

    def test_source_checks_cover_failures_before_the_delivery_monitor(self):
        early = source_design("birch_source_early")
        miss = source_design("birch_source_miss")
        for rtl in (early, miss):
            before, _ = self.report("birch", rtl=rtl, contract=RETURN)
            for key in ("delivery_check", "progress_check", "return_check"):
                self.assertEqual([r[key]["status"] for r in before if key in r], ["proven"])
            after, _ = self.report("birch", rtl=rtl, contract=SOURCE)
            self.assertEqual([r for r in after if r["rule"] not in ("Data_ready", "Data_accept")], before)
        ready, accept = self.source_checks(early)
        self.assertEqual(ready["failure"], "early_ready")
        self.assertEqual(accept["status"], "proven")
        self.assertTrue(ready["trace"][-1]["pending"])
        ready, accept = self.source_checks(miss)
        self.assertEqual(ready["status"], "proven")
        self.assertEqual(accept["failure"], "missed_accept")
        last = accept["trace"][-1]
        self.assertTrue(last["offer"] and last["ready"] and not last["accept"])
        self.assertEqual(last["sent"][-1], "0")

    def test_source_labels_and_shortest_prefixes(self):
        cases = json.loads((BENCH / "progress/source_handshake.json").read_text())["cases"]
        self.assertEqual(len(cases), 20)
        for case in cases:
            name, model = case["design"], case["clock_model"]
            with self.subTest(name=name, model=model):
                checks = self.source_checks(source_design(name), SOURCE.replace("free", model))
                for rule, check in zip(("ready", "accept"), checks):
                    self.assertEqual(check["source_offer"], "birch.offer")
                    self.assertEqual(check["return_ready"], "birch.ready")
                    self.assertEqual(check.get("failure", check["status"]), case[rule])
                    self.assertEqual(len(check["trace"]) or None, case[rule + "_edges"])
                    pending = False
                    for step in check["trace"]:
                        self.assertEqual(step["pending"], pending)
                        if step["edge"] == "S":
                            self.assertEqual(step["offer"], step["inputs"]["birch.offer"])
                        pending = step["accept"] or (pending and not step["take"])

    def test_source_checks_do_not_need_a_deadline_or_continued_permission(self):
        contract = (BENCH / "delivery.yaml").read_text() + "    return_ready: ready\n    source_offer: offer\n"
        rtl = source_design("birch_source_early")
        mode = LOCAL + "set_case_analysis -name allow -value 0\n"
        ready, accept = self.source_checks(rtl, contract, sgdc=mode)
        self.assertEqual(ready["failure"], "early_ready")
        self.assertEqual(accept["status"], "proven")
        mode = LOCAL + "set_case_analysis -name offer -value 0\n"
        checks = self.source_checks(rtl, contract, sgdc=mode)
        self.assertEqual([c["status"] for c in checks], ["unproven", "unproven"])
        self.assertTrue(all(not c["trace"] for c in checks))

    def test_source_unsupported_and_budget_are_not_proofs(self):
        for name in ("src", "rst_n", "msg", "missing"):
            with self.subTest(name=name):
                checks = self.source_checks(repaired("birch"), SOURCE.replace("source_offer: offer", f"source_offer: {name}"))
                self.assertEqual([c["status"] for c in checks], ["unsupported", "unsupported"])
        _, accept = self.source_checks(source_design("birch_source_second"), extra=("--data-hold-depth", "3"))
        self.assertEqual(accept["status"], "unproven")
        self.assertNotIn("failure", accept)
        self.assertEqual(accept["trace"], [])

    def test_accept_modes_distinguish_first_and_dependent_faults(self):
        for mask, independent in ((52, False), (84, True)):
            with self.subTest(mask=mask):
                _, check = self.source_checks(source_design(f"birch_source_mask{mask:03d}"))
                modes = check["failure_modes"]
                self.assertEqual(set(modes), {"missed_accept", "accept_without_offer", "accept_without_ready"})
                self.assertTrue(all(m["status"] == "violated" for m in modes.values()))
                self.assertTrue(modes[check["failure"]]["primary_trace"])
                self.assertNotIn("trace", modes[check["failure"]])
                self.assertTrue(modes["missed_accept"]["can_be_first"])
                self.assertTrue(modes["accept_without_offer"]["can_be_first"])
                late = modes["accept_without_ready"]
                self.assertIs(late["can_be_first"], independent)
                first, last = late["trace"]
                self.assertTrue(first["accept"] and first["ready"])
                self.assertIs(first["offer"], independent)
                self.assertTrue(last["offer"] and last["accept"] and not last["ready"])

    def test_accept_modes_retain_primary_witness_under_a_depth_limit(self):
        rtl = source_design("birch_source_mask084")
        _, full = self.source_checks(rtl)
        _, limited = self.source_checks(rtl, extra=("--data-hold-depth", "1"))
        self.assertEqual(limited["status"], "violated")
        self.assertEqual(limited["failure"], full["failure"])
        self.assertEqual(limited["trace"], full["trace"])
        modes = limited["failure_modes"]
        self.assertEqual(modes["accept_without_ready"]["status"], "unproven")
        self.assertIn("depth", modes["accept_without_ready"]["reason"])
        self.assertNotIn("trace", modes["accept_without_ready"])
        self.assertEqual(modes["missed_accept"]["status"], "violated")
        self.assertEqual(modes["accept_without_offer"]["status"], "violated")

    def test_accept_modes_match_independent_prefix_searches(self):
        labels = json.loads((BENCH / "progress/acceptance_modes.json").read_text())
        for case in labels["cases"]:
            name, model = case["design"], case["clock_model"]
            with self.subTest(name=name, model=model):
                _, check = self.source_checks(acceptance_modes.design(name), SOURCE.replace("free", model))
                lengths = [ref["edges"] for ref in case["modes"].values() if ref["edges"] is not None]
                if not lengths:
                    self.assertEqual(check["status"], "proven")
                    self.assertNotIn("failure_modes", check)
                    continue
                self.assertEqual(len(check["trace"]), min(lengths))
                for failure, ref in case["modes"].items():
                    mode = check["failure_modes"][failure]
                    if ref["edges"] is None:
                        self.assertEqual(mode, {"status": "proven"})
                        continue
                    self.assertEqual(mode["status"], "violated")
                    self.assertIs(mode["can_be_first"], ref["clean_edges"] is not None)
                    self.assertEqual(mode.get("primary_trace", False), failure == check["failure"])
                    path = check["trace"] if mode.get("primary_trace") else mode["trace"]
                    self.assertEqual(len(path), ref["clean_edges"] or ref["edges"])
                    errors = [acceptance_modes.violation(s["offer"], s["ready"], s["accept"]) for s in path]
                    self.assertEqual(errors[-1], failure)
                    self.assertEqual(any(errors[:-1]), not mode["can_be_first"])

    def test_accept_modes_do_not_infer_dependency_from_a_search_limit(self):
        for model in ("free", "periodic"):
            with self.subTest(model=model):
                _, check = self.source_checks(acceptance_modes.design("birch_modes_shortcut"),
                                              SOURCE.replace("free", model), extra=("--data-hold-depth", "2"))
                mode = check["failure_modes"]["accept_without_ready"]
                self.assertEqual(mode["status"], "violated")
                self.assertNotIn("can_be_first", mode)
                self.assertIn("depth", mode["reason"])
                self.assertEqual(len(mode["trace"]), 2)

    def test_source_accept_truth_tables(self):
        for mask in range(256):
            rtl = source_design(f"birch_source_mask{mask:03d}")
            for model in ("free", "periodic"):
                with self.subTest(mask=mask, model=model):
                    ready, accept = self.source_checks(rtl, SOURCE.replace("free", model))
                    # A second acceptance while full toggles the request back.
                    expected = "unproven" if mask < 16 else "early_ready" if mask & 15 else "proven"
                    self.assertEqual(ready.get("failure", ready["status"]), expected)
                    if mask == 0xc0:
                        self.assertEqual(accept["status"], "proven")
                        continue
                    self.assertEqual(accept["status"], "violated")
                    self.assertEqual(len(accept["trace"]), 2 if mask >> 4 == 12 else 1)
                    last = accept["trace"][-1]
                    index = 4 * last["ready"] + 2 * last["offer"] + int(last["sent"][-1])
                    self.assertEqual(last["accept"], bool(mask & (1 << index)))
                    self.assertNotEqual(last["accept"], last["ready"] and last["offer"])
                    # The lower nibble runs only once the slot is full.
                    # Entering it without a prior error requires an offered
                    # word to have been accepted while ready (bits 6 or 7).
                    modes = accept["failure_modes"]
                    reachable = {
                        "missed_accept": mask & 0xc0 != 0xc0,
                        "accept_without_offer": bool(mask & 0x30 or (mask & 0xf0 and mask & 3)),
                        "accept_without_ready": bool(mask & 0xf0 and mask & 12),
                    }
                    for name, present in reachable.items():
                        mode = modes[name]
                        self.assertEqual(mode["status"], "violated" if present else "proven")
                        if present:
                            self.assertEqual(mode["can_be_first"], name != "accept_without_ready" or bool(mask & 0xc0))

    def test_independent_pdr_labels_and_shortest_traces(self):
        reference = json.loads((BENCH / "progress/cases.json").read_text())
        self.assertEqual(len(reference["cases"]), 8)
        for case in reference["cases"]:
            with self.subTest(case=case):
                name = case["design"]
                contract = PROGRESS.replace("free", case["clock_model"])
                top = name.split("_")[0]
                check, safety = self.progress(top, contract, rtl=repaired(name))
                self.assertEqual(safety["status"], "proven")
                self.assertEqual(check["status"], case["status"])
                self.assertEqual(len(check["trace"]) or None, case["first_failure_edges"])
                for key, value in reference["progress"].items():
                    self.assertEqual(check[key], f"{top}.{value}" if key == "progress_allow" else value)
                if case["clock_model"] == "periodic":
                    self.assertEqual(check["source_period_ns"], reference["periods_ns"]["src"])
                    self.assertEqual(check["dest_period_ns"], reference["periods_ns"]["dst"])

    def return_check(self, rtl, contract=RETURN, **kwargs):
        rows, md = self.report("birch", contract=contract, rtl=rtl, **kwargs)
        row, = [r for r in rows if r["rule"] == "Data_return"]
        check = row["return_check"]
        self.assertNotIn("progress_check", row)
        self.assertNotIn("delivery_check", row)
        self.assertEqual(row["category"], {"proven": "INFO", "violated": "VIOLATION",
                                           "unsupported": "CAUTION", "unproven": "CAUTION"}[check["status"]])
        self.assertIn("Data return", md)
        return check

    def test_a_good_take_can_leave_the_sender_blocked(self):
        rtl = return_design("birch_return_lost")
        forward, safety = self.progress(rtl=rtl)
        self.assertEqual((safety["status"], forward["status"]), ("proven", "proven"))
        check = self.return_check(rtl)
        self.assertEqual(check["return_ready"], "birch.ready")
        self.assertEqual((check["status"], check["classification"]), ("violated", "blocked"))
        self.assertTrue(check["trace"][-1]["take"])
        self.assertNotIn("recovery", check)
        self.assertNotIn("loop_start", check)

    def test_ready_return_is_opt_in_and_independent_of_deadlines(self):
        rtl = repaired("birch")
        rows, _ = self.report("birch", rtl=rtl, contract=PROGRESS)
        self.assertFalse(any("return_check" in r for r in rows))
        both, _ = self.report("birch", rtl=rtl, contract=RETURN)
        self.assertEqual([r for r in both if r["rule"] != "Data_return"], rows)
        standalone = (BENCH / "delivery.yaml").read_text() + "    return_ready: ready\n"
        check = self.return_check(rtl, standalone)
        self.assertEqual((check["status"], check["classification"]), ("proven", "eventual"))
        self.assertEqual(check["trace"], [])
        self.assertNotIn("progress_allow", check)

    def test_return_needs_a_reachable_take(self):
        check = self.return_check(return_design("birch_return_no_take"))
        self.assertEqual(check["status"], "unproven")
        self.assertIn("take", check["reason"])
        self.assertNotIn("classification", check)

    def test_invalid_ready_binding_does_not_hide_a_delivery(self):
        for name in ("unbound", "msg", "src", "rst_n"):
            with self.subTest(name=name):
                rows, _ = self.report("birch", contract=RETURN.replace("return_ready: ready", f"return_ready: {name}"))
                self.assertEqual([r["return_check"]["status"] for r in rows if "return_check" in r], ["unsupported"])
                self.assertEqual([r["delivery_check"]["status"] for r in rows if "delivery_check" in r], ["proven"])

    def test_return_ready_matches_independent_reachability(self):
        cases = json.loads((BENCH / "progress/return_ready.json").read_text())["cases"]
        self.assertEqual(len(cases), 16)
        for case in cases:
            name, model, expected = case["design"], case["clock_model"], case["status"]
            with self.subTest(name=name, model=model):
                check = self.return_check(return_design(name), RETURN.replace("free", model))
                self.assertEqual(check.get("classification", check["status"]), expected)
                trace = check["trace"]
                if expected in ("eventual", "unproven"):
                    self.assertEqual(check["status"], "proven" if expected == "eventual" else "unproven")
                    self.assertEqual(trace, [])
                    continue
                self.assertEqual(check["status"], "violated")
                self.assertTrue(all(s["edge"] == "S" or not s["ready"] for s in trace))
                start = check.get("loop_start", len(trace))
                prefix = trace[:start]
                last_take = max(i for i, step in enumerate(prefix) if step["take"])
                self.assertFalse(any(step["ready"] for step in trace[last_take:]))
                if expected == "blocked":
                    self.assertNotIn("loop_start", check)
                    self.assertNotIn("recovery", check)
                    if name == "birch_return_sticky":
                        self.assertEqual(sum(s["take"] for s in trace), 2)
                        self.assertTrue(any(s["ready"] and s["accept"] for s in trace[:last_take]))
                    continue
                loop = trace[start:]
                self.assertEqual({s["edge"] for s in loop}, {"S", "D"})
                recovery = check["recovery"]
                path = recovery["trace"]
                self.assertEqual(path[-1]["edge"], "S")
                self.assertEqual([s["ready"] for s in path], [False] * (len(path) - 1) + [True])
                if model == "periodic":
                    self.assertEqual(len(loop) % 23, 0)
                    self.assertEqual([s["edge"] for s in path], [s["edge"] for s in loop[:len(path)]])
                if name in ("birch_return_live", "birch_return_allow"):
                    signal = "birch.allow" if name.endswith("allow") else "birch.msg[0]"
                    self.assertEqual(recovery["changed_inputs"], {signal: 1})
                    self.assertEqual(loop[len(path) - 1]["inputs"][signal], 0)
                    self.assertFalse(path[-1]["accept"])
                else:
                    self.assertNotIn("changed_inputs", recovery)
                    if name == "birch_return_registered":
                        self.assertEqual(sum(s["edge"] == "S" for s in path), 2)

    def test_return_starts_at_take_even_if_permission_was_low_at_acceptance(self):
        # Both masks require allow=0 to accept. A later allow=1 permits
        # consumption, so a real return must still be checked.
        for mask, expected in ((1, "blocked"), (17, "starvation")):
            with self.subTest(mask=mask):
                rows, _ = self.report("birch", rtl=return_design(f"birch_return_mask{mask:03d}"), contract=RETURN)
                deadline, = [r["progress_check"] for r in rows if "progress_check" in r]
                check, = [r["return_check"] for r in rows if "return_check" in r]
                self.assertEqual(deadline["status"], "unproven")
                self.assertEqual(check["classification"], expected)
                self.assertTrue(any(s["accept"] and not s["inputs"]["birch.allow"] for s in check["trace"]))
                self.assertTrue(any(s["take"] and s["inputs"]["birch.allow"] for s in check["trace"]))

    def test_return_case_levels_and_resource_limits(self):
        # Keep the first offer possible even if the grant is fixed low.
        rtl = (repaired("birch").replace("src, dst,", "src, dst, grant,")
               .replace("ready = toggle == ret1", "ready = (toggle == ret1) && (!toggle || grant)"))
        for level, expected in ((None, "starvation"), (0, "blocked"), (1, "eventual")):
            with self.subTest(level=level):
                mode = LOCAL if level is None else LOCAL + f"set_case_analysis -name grant -value {level}\n"
                check = self.return_check(rtl, sgdc=mode)
                self.assertEqual(check["classification"], expected)
        check = self.return_check(rtl, RETURN.replace("free", "periodic"), extra=("--data-hold-depth", "14"))
        self.assertEqual(check["status"], "unproven")
        self.assertNotIn("classification", check)
        self.assertEqual(check["trace"], [])

    def test_return_guards_distinguish_unreachable_from_blocked(self):
        # Before the first acceptance toggle is low. After a take it
        # alternates, so each half of the table must eventually open.
        for mask in range(256):
            rtl = return_design(f"birch_return_mask{mask:03d}")
            if not (mask & 15):
                expected = "unproven"
            elif not (mask & 240):
                expected = "blocked"
            else:
                expected = "eventual" if mask == 255 else "starvation"
            for model in ("free", "periodic"):
                with self.subTest(mask=mask, model=model):
                    check = self.return_check(rtl, RETURN.replace("free", model))
                    self.assertEqual(check.get("classification", check["status"]), expected)
                    if expected == "starvation":
                        recovery = check["recovery"]
                        self.assertTrue(recovery["trace"][-1]["ready"])
                        self.assertLessEqual(set(recovery["changed_inputs"]), {"birch.msg[0]", "birch.allow"})

    def test_progress_is_opt_in_and_independent(self):
        rows, _ = self.report("birch")
        self.assertFalse(any(r["rule"] == "Data_progress" for r in rows))
        for top in ("birch", "cedar"):
            with self.subTest(top=top):
                check, safety = self.progress(top)
                self.assertEqual((check["status"], safety["status"]), ("proven", "proven"))
                self.assertEqual(safety, self.check(top)[1])
                self.assertEqual(check["progress_allow"], f"{top}.allow")
                self.assertEqual((check["progress_source_edges"], check["progress_dest_edges"]), (4, 6))

    def test_stuck_even_word_has_a_replayable_deadline_witness(self):
        rtl = repaired("birch_drop_zero")
        for model in ("free", "periodic"):
            with self.subTest(model=model):
                check, safety = self.progress(rtl=rtl, contract=PROGRESS.replace("free", model))
                self.assertEqual(safety["status"], "proven")
                self.assertEqual((check["status"], check["failure"]), ("violated", "deadline"))
                trace = check["trace"]
                start, = [i for i, step in enumerate(trace) if step["accept"]]
                self.assertEqual(trace[start]["sent"][-1], "0")
                self.assertEqual(trace[-1]["expected"], trace[start]["sent"])
                self.assertTrue(all(s["inputs"]["birch.allow"] and not s["take"] for s in trace[start:]))
                edges = "".join(s["edge"] for s in trace[start+1:])
                self.assertEqual(edges[-1], "D")
                self.assertGreaterEqual(edges.count("S"), 4)
                self.assertGreaterEqual(edges.count("D"), 6)
                if model == "free":
                    self.assertEqual(len(edges), 10)

    def test_deadline_counts_only_edges_after_acceptance_and_includes_current_take(self):
        # A synchronized request can be consumed on D3. A D2 deadline is too early.
        for dest, expected in ((1, "violated"), (2, "violated"), (3, "proven")):
            with self.subTest(dest=dest):
                contract = PROGRESS.replace("edges: 4", "edges: 1").replace("edges: 6", f"edges: {dest}")
                check, _ = self.progress(contract=contract)
                self.assertEqual(check["status"], expected)
                if dest < 3:
                    edges = "".join(s["edge"] for s in check["trace"])
                    self.assertEqual((edges[0], edges[-1], edges.count("S"), edges.count("D")), ("S", "D", 2, dest))

    def test_free_order_can_delay_publication(self):
        free, _ = self.progress("dune")
        self.assertEqual((free["status"], free["failure"]), ("violated", "deadline"))
        periodic, _ = self.progress("dune", contract=PROGRESS.replace("free", "periodic"))
        self.assertEqual(periodic["status"], "proven")

    def test_no_eligible_offer_cannot_prove_progress(self):
        for rtl, sgdc in ((repaired("birch"), LOCAL + "set_case_analysis -name allow -value 0\n"),
                          (repaired("birch").replace("ready && offer", "ready && offer && !allow"), LOCAL)):
            with self.subTest(sgdc=sgdc):
                check, _ = self.progress(rtl=rtl, sgdc=sgdc)
                self.assertEqual(check["status"], "unproven")
                self.assertNotIn("liveness", check)

    def test_permission_is_sampled_per_event_and_per_transfer(self):
        rtl = repaired("birch").replace("    logic toggle", """    logic blocked;
    always_ff @(posedge src) begin
        if (!rst_n) blocked <= 0;
        else if (!allow) blocked <= 1;
    end
    logic toggle""").replace("take = allow", "take = allow && !blocked")
        # A stall before acceptance can poison the next permitted transfer.
        check, _ = self.progress(rtl=rtl)
        self.assertEqual(check["status"], "violated")
        trace = check["trace"]
        start = next(i for i, s in enumerate(trace) if s["accept"])
        self.assertTrue(any(not s["inputs"]["birch.allow"] for s in trace[:start]))
        self.assertTrue(all(s["inputs"]["birch.allow"] for s in trace[start:]))
        # A low S sample cancels this window even if every D sample is high.
        rtl = rtl.replace("if (!rst_n) blocked", "if (!rst_n || accept) blocked")
        check, _ = self.progress(rtl=rtl)
        self.assertEqual(check["status"], "proven")

    def test_no_consumption_and_overwrites_cannot_hide_a_missed_deadline(self):
        for accept in ("ready && offer", "1'b1"):
            with self.subTest(accept=accept):
                rtl = (repaired("birch").replace("ready && offer", accept)
                       .replace("allow && (synced != receipt)", "1'b0"))
                check, safety = self.progress(rtl=rtl)
                self.assertEqual((check["status"], check["failure"]), ("violated", "deadline"))
                self.assertEqual(check["trace"][0]["sent"], check["trace"][-1]["expected"])
                self.assertEqual(safety["status"], "unproven" if "offer" in accept else "violated")

    def test_exhaustive_clock_fair_reference(self):
        oracle = json.loads((BENCH / "progress/liveness.json").read_text())
        self.assertEqual(len(oracle["cases"]), 10)
        for case in oracle["cases"]:
            with self.subTest(case=case):
                name = case["design"]
                contract = PROGRESS.replace("free", case["clock_model"])
                check, safety = self.progress(name.split("_")[0], contract, rtl=repaired(name))
                self.assertEqual(safety["status"], "proven")
                live = check["liveness"]
                self.assertEqual(live["classification"], case["status"])
                self.assertEqual(live["status"], "proven" if case["status"] == "eventual" else "violated")

    def test_every_two_input_take_predicate(self):
        for mask in range(16):
            # Each pair of bits covers both live inputs for one held value.
            if not (mask & 3) or not (mask & 12):
                expected = "blocked"
            else:
                expected = "eventual" if mask == 15 else "starvation"
            rtl = repaired(f"birch_mask{mask:02d}")
            for model in ("free", "periodic"):
                with self.subTest(mask=mask, model=model):
                    check, _ = self.progress(rtl=rtl, contract=PROGRESS.replace("free", model))
                    self.assertEqual(check["liveness"]["classification"], expected)
                    live = check["liveness"]
                    if expected == "starvation":
                        self.assertEqual(list(live["recovery"]["changed_inputs"]), ["birch.msg[0]"])
                    else:
                        self.assertNotIn("recovery", live)

    def test_recovery_respects_declared_levels(self):
        rtl = (repaired("birch").replace("src, dst,", "src, dst, grant,")
               .replace("take = allow &&", "take = allow && grant &&"))
        for level, expected in ((None, "starvation"), (0, "blocked"), (1, "eventual")):
            with self.subTest(level=level):
                mode = LOCAL if level is None else LOCAL + f"set_case_analysis -name grant -value {level}\n"
                check, _ = self.progress(rtl=rtl, sgdc=mode)
                self.assertEqual(check["liveness"]["classification"], expected)

    def test_deadline_does_not_imply_permanent_blockage(self):
        for model in ("free", "periodic"):
            with self.subTest(model=model):
                check, _ = self.progress("dune", PROGRESS.replace("free", model))
                self.assertEqual(check["status"], "violated" if model == "free" else "proven")
                live = check["liveness"]
                self.assertEqual((live["status"], live["classification"]), ("proven", "eventual"))
                self.assertNotIn("loop_start", live)

    def test_input_starvation_has_a_repeatable_fair_loop(self):
        rtl = repaired("birch_starve")
        for model in ("free", "periodic"):
            with self.subTest(model=model):
                check, _ = self.progress(contract=PROGRESS.replace("free", model), rtl=rtl)
                live = check["liveness"]
                self.assertEqual((live["status"], live["classification"]), ("violated", "starvation"))
                trace = live["trace"]
                self.assertGreater(live["loop_start"], 0)
                self.assertTrue(any(s["accept"] for s in trace[:live["loop_start"]]))
                loop = trace[live["loop_start"]:]
                self.assertEqual({s["edge"] for s in loop}, {"S", "D"})
                self.assertTrue(all(not s["take"] and s["inputs"]["birch.allow"] for s in loop))
                self.assertTrue(all(s["sent"][-1] == "0" for s in loop if s["edge"] == "D"))
                if model == "periodic":
                    self.assertEqual(len(loop) % 23, 0)
                    self.assertEqual(sum(s["edge"] == "S" for s in loop) * 23, 13 * len(loop))

    def test_blocked_offer_has_no_possible_take_even_with_new_inputs(self):
        for qualifier in ("payload[0]", "msg[0] && payload[0]"):
            with self.subTest(qualifier=qualifier):
                rtl = repaired("birch").replace("take = allow &&", f"take = allow && {qualifier} &&")
                check, _ = self.progress(rtl=rtl)
                live = check["liveness"]
                self.assertEqual((live["status"], live["classification"]), ("violated", "blocked"))
                self.assertNotIn("loop_start", live)
                offer, = [s for s in live["trace"] if s["accept"]]
                self.assertEqual(offer["sent"][-1], "0")
                self.assertTrue(offer["inputs"]["birch.allow"])

    def test_recovery_branches_from_the_repeated_state(self):
        for model in ("free", "periodic"):
            with self.subTest(model=model):
                rows, md = self.report("birch", rtl=repaired("birch_starve"),
                                       contract=PROGRESS.replace("free", model))
                live, = [r["progress_check"]["liveness"] for r in rows if r["rule"] == "Data_progress"]
                loop = live["trace"][live["loop_start"]:]
                recovery = live["recovery"]
                trace = recovery["trace"]
                self.assertEqual(len(trace), 1 + next(i for i, step in enumerate(loop) if step["edge"] == "D"))
                self.assertEqual(trace[:-1], loop[:len(trace) - 1])
                self.assertEqual(recovery["changed_inputs"], {"birch.msg[0]": 1})
                before, after = loop[len(trace) - 1], trace[-1]
                self.assertEqual(after["inputs"], {**before["inputs"], "birch.msg[0]": 1})
                self.assertEqual((after["edge"], after["take"]), ("D", True))
                self.assertEqual(after["expected"], before["expected"])
                self.assertEqual(after["received"], before["expected"])
                self.assertIn("birch.msg[0]", md)

    def test_recovery_does_not_claim_a_correct_capture(self):
        rtl = repaired("birch_starve").replace("result <= payload;", "result <= ~payload;")
        check, safety = self.progress(rtl=rtl)
        last = check["liveness"]["recovery"]["trace"][-1]
        self.assertTrue(last["take"])
        self.assertNotEqual(last["expected"], last["received"])
        self.assertEqual(safety["failure"], "mismatch")

    def test_recovery_matches_receiver_variants(self):
        cases = json.loads((BENCH / "progress/recovery.json").read_text())["cases"]
        self.assertEqual(len(cases), 12)
        for case in cases:
            name, model = case["design"], case["clock_model"]
            with self.subTest(name=name, model=model):
                check, _ = self.progress(contract=PROGRESS.replace("free", model), rtl=repaired(name))
                live = check["liveness"]
                self.assertEqual(live["classification"], case["status"])
                if case["status"] == "eventual":
                    self.assertNotIn("recovery", live)
                    continue
                loop = live["trace"][live["loop_start"]:]
                recovery = live["recovery"]
                path = recovery["trace"]
                edges = "".join(s["edge"] for s in path)
                self.assertEqual(path[-1]["edge"], "D")
                self.assertEqual([s["take"] for s in path], [False] * (len(path) - 1) + [True])
                self.assertTrue(all(s["inputs"]["birch.allow"] == 1 for s in path))
                self.assertTrue(all(s["expected"] == loop[0]["expected"] for s in path))
                if model == "periodic":
                    self.assertEqual(edges, "".join(loop[i % len(loop)]["edge"] for i in range(len(path))))
                if name == "birch_registered":
                    self.assertNotIn("changed_inputs", recovery)
                    self.assertEqual(edges.count("D"), 2)
                    self.assertEqual(path[edges.index("D")]["inputs"]["birch.msg[0]"], 1)
                elif name == "birch_order":
                    self.assertNotIn("changed_inputs", recovery)
                    self.assertNotEqual(edges, "".join(s["edge"] for s in loop[:len(path)]))
                else:
                    changes = {"birch.msg[0]": int(name != "birch_invert")}
                    if name == "birch_joint":
                        changes["birch.msg[1]"] = 1
                    self.assertEqual(recovery["changed_inputs"], changes)
                    self.assertEqual(path[:-1], loop[:len(path) - 1])
                    self.assertEqual(path[-1]["inputs"], {**loop[len(path) - 1]["inputs"], **changes})

    def test_recovery_cannot_change_a_case_constraint(self):
        rtl = (repaired("birch_starve").replace("src, dst,", "src, dst, grant,")
               .replace("allow && msg[0]", "allow && (grant || msg[0])"))
        check, _ = self.progress(rtl=rtl, sgdc=LOCAL + "set_case_analysis -name grant -value 0\n")
        recovery = check["liveness"]["recovery"]
        self.assertEqual(recovery["changed_inputs"], {"birch.msg[0]": 1})
        self.assertTrue(all(s["inputs"]["birch.grant"] == 0 for s in recovery["trace"]))

    def test_minimum_recovery_change_for_every_live_guard(self):
        def index(step):
            inputs = step["inputs"]
            return 4 * inputs["birch.offer"] + 2 * inputs["birch.msg[1]"] + inputs["birch.msg[0]"]

        for mask in range(256):
            rtl = repaired(f"birch_live{mask:03d}")
            enabled = [value for value in range(8) if mask & (1 << value)]
            for model in ("free", "periodic"):
                with self.subTest(mask=mask, model=model):
                    check, _ = self.progress(rtl=rtl, contract=PROGRESS.replace("free", model))
                    live = check["liveness"]
                    if mask in (0, 255):
                        self.assertEqual(live["classification"], "blocked" if mask == 0 else "eventual")
                        continue
                    self.assertEqual(live["classification"], "starvation")
                    loop = live["trace"][live["loop_start"]:]
                    first = next(i for i, step in enumerate(loop) if step["edge"] == "D")
                    path = live["recovery"]["trace"]
                    self.assertEqual(path[:-1], loop[:first])
                    before, after = index(loop[first]), index(path[-1])
                    self.assertNotIn(before, enabled)
                    self.assertIn(after, enabled)
                    minimum = min((value ^ before).bit_count() for value in enabled)
                    self.assertEqual((before ^ after).bit_count(), minimum)
                    self.assertEqual(len(live["recovery"]["changed_inputs"]), minimum)

    def test_liveness_search_covers_more_than_the_first_miss(self):
        # Any offer misses this deadline. Only a later acceptance can enter the trap.
        rtl = repaired("birch").replace("take = allow &&", "take = allow && !receipt &&")
        early = PROGRESS.replace("edges: 4", "edges: 1").replace("edges: 6", "edges: 1")
        check, _ = self.progress(rtl=rtl, contract=early)
        self.assertEqual(len(check["trace"]), 3)
        self.assertEqual(check["liveness"]["classification"], "blocked")
        self.assertGreaterEqual(sum(s["accept"] for s in check["liveness"]["trace"]), 2)

    def test_liveness_budget_preserves_the_deadline_witness(self):
        # The periodic starvation loop must include at least 23 events.
        rtl = repaired("birch_starve")
        contract = PROGRESS.replace("free", "periodic")
        full, _ = self.progress(contract=contract, rtl=rtl)
        limited, _ = self.progress(contract=contract, rtl=rtl, extra=("--data-hold-depth", "14"))
        self.assertEqual(limited["status"], "violated")
        self.assertEqual(limited["trace"], full["trace"])
        self.assertEqual(limited["liveness"]["status"], "unproven")
        self.assertNotIn("classification", limited["liveness"])
        self.assertNotIn("loop_start", limited["liveness"])

    def test_progress_does_not_certify_data_integrity(self):
        check, safety = self.progress("dune", rtl=mailbox("dune"), contract=PROGRESS.replace("free", "periodic"))
        self.assertEqual(check["status"], "proven")
        self.assertEqual(safety["failure"], "mismatch")

    def test_invalid_permission_and_limits_are_local_to_the_progress_check(self):
        for pin in ("missing", "result", "synced", "src", "rst_n"):
            with self.subTest(pin=pin):
                check, safety = self.progress(contract=PROGRESS.replace("allow: allow", f"allow: {pin}"))
                self.assertEqual((check["status"], safety["status"]), ("unsupported", "proven"))
        for option in ("--data-hold-depth", "--data-hold-bdd-nodes"):
            check, _ = self.progress(extra=(option, "2"))
            self.assertEqual(check["status"], "unproven")

    def test_local_enable_stays_variable(self):
        for top in ("birch", "cedar", "dune"):
            with self.subTest(top=top):
                row, delivery, _ = self.check(top)
                self.assertEqual((row["category"], row["sync_type"]), ("INFO", "mux_sync"))
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "proven"))
                notes = row["hold_check"]["assumptions"]
                self.assertEqual([s for s in notes if "allow" in s],
                                 [f"SGDC input {top}.allow is launched by dst."])

    def test_undeclared_foreign_and_disabled(self):
        for sgdc, extended in ((CLOCKS, True), (LOCAL.replace("-clock dst", "-clock src"), True), (LOCAL, False)):
            with self.subTest(sgdc=sgdc, extended=extended):
                row, delivery, _ = self.check(sgdc=sgdc, extended=extended)
                self.assertEqual(row["category"], "VIOLATION")
                self.assertIn("allow", row["hold_check"]["reason"])
                self.assertEqual(row["hold_check"]["unsettled_inputs"], ["birch.allow"])
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "proven"))

    def test_same_domain_must_match_period_and_edge(self):
        rtl = repaired("birch").replace("src, dst,", "src, dst, other,")
        for period, edge, expected in ((13, "posedge", "INFO"), (26, "posedge", "VIOLATION"),
                                       (13, "negedge", "VIOLATION")):
            with self.subTest(period=period, edge=edge):
                sgdc = CLOCKS + f"clock -name other -period {period} -domain B\ninput -name allow -clock other\n"
                row, _, _ = self.check(sgdc=sgdc, rtl=rtl.replace("posedge dst", f"{edge} dst"))
                self.assertEqual(row["category"], expected)

    def test_every_enable_needs_its_own_clock(self):
        rtl = (repaired("birch").replace("src, dst,", "src, dst, permit,")
               .replace("take = allow", "take = permit && allow"))
        for clock in ("", "src", "dst"):
            with self.subTest(clock=clock):
                sgdc = LOCAL + (f"input -name permit -clock {clock}\n" if clock else "")
                row, _, _ = self.check(rtl=rtl, sgdc=sgdc)
                self.assertEqual(row["category"], "INFO" if clock == "dst" else "VIOLATION")
                if clock != "dst":
                    self.assertIn("permit", row["hold_check"]["reason"])
                    self.assertNotIn("allow", row["hold_check"]["reason"])
                    self.assertEqual(row["hold_check"]["unsettled_inputs"], ["birch.permit"])
                else:
                    self.assertNotIn("unsettled_inputs", row["hold_check"])

    def test_waveform_and_asynchronous_groups_override_shared_domain(self):
        rtl = repaired("birch").replace("src, dst,", "src, dst, other,")
        sgdc = (CLOCKS.replace("dst -period", "dst -tag T1 -edge {0 6} -period")
                + "clock -name other -tag T2 -period 13 -domain B -edge {0 6}\ninput -name allow -clock other\n")
        for clocks, expected in ((sgdc, "INFO"), (sgdc.replace("B -edge {0 6}", "B -edge {1 7}"), "VIOLATION"),
                                 (sgdc + "sg_clock_group -group1 T1 -group2 T2\n", "VIOLATION")):
            with self.subTest(clocks=clocks):
                row, _, _ = self.check(sgdc=clocks, rtl=rtl)
                self.assertEqual(row["category"], expected)

    def test_a_sampled_clock_is_not_a_local_data_input(self):
        rtl = repaired("birch").replace("take = allow", "take = src")
        row, _, _ = self.check(rtl=rtl, sgdc=CLOCKS + "input -name src -clock dst\n")
        self.assertEqual(row["category"], "VIOLATION")
        self.assertIn("src", row["hold_check"]["reason"])

    def test_output_clock_cannot_change_a_hold_proof(self):
        before, _, _ = self.check(sgdc=CLOCKS)
        after, _, _ = self.check(sgdc=CLOCKS + "output -name result -clock dst\n")
        self.assertEqual(after["hold_check"], before["hold_check"])

    def test_foreign_qualifiers_still_need_review(self):
        for guard, signal in (("(toggle == synced)", "toggle"), ("payload[0]", "payload")):
            with self.subTest(guard=guard):
                rtl = repaired("birch").replace("take = allow", f"take = allow && {guard}")
                row, delivery, rows = self.check(rtl=rtl)
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "proven"))
                self.assertEqual(row["category"], "VIOLATION")
                self.assertTrue(any(r["source"] == f"birch.{signal}" and r["dest"] == "birch.receipt"
                                    and r["rule"] == "Ac_cdc01" and r["category"] == "VIOLATION" for r in rows))

    def test_permission_on_one_lane_cannot_cover_the_other(self):
        rtl = repaired("birch").replace(
            "result <= payload;\n            end",
            "result[0] <= payload[0];\n            end\n"
            "            if ((synced != receipt) && payload[0]) result[1] <= payload[1];")
        row, delivery, _ = self.check(rtl=rtl)
        self.assertEqual((row["hold_check"]["status"], delivery["status"]), ("proven", "violated"))
        self.assertEqual(row["category"], "VIOLATION")

    def test_independent_failures(self):
        row, _, _ = self.check(extra=("--sync-stages", "3"))
        self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "unproven"))
        for top, hold in (("birch", "violated"), ("dune", "proven")):
            with self.subTest(top=top):
                row, delivery, _ = self.check(top, rtl=mailbox(top))
                self.assertEqual((row["hold_check"]["status"], delivery["status"]), (hold, "violated"))


if __name__ == "__main__":
    unittest.main()
