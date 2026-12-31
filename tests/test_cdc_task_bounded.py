"""Check automatic task expansion against independently simulated FF-pair labels."""

import json
import sys
import tempfile
import unittest
from dataclasses import replace
from itertools import chain, product
from pathlib import Path
from types import SimpleNamespace

BIN = Path(sys.argv.pop(1)).resolve()
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench.cdc_structural.score.route_pairs import observe
from bench.cdc_structural.score.score import analyze
from bench.cdc_structural.tasks.bindings.actuals.check_labels import cases as actuals
from bench.cdc_structural.tasks.bindings.actuals.check_labels import (
    controls as actual_controls,
)
from bench.cdc_structural.tasks.bindings.actuals.designs import order_probe
from bench.cdc_structural.tasks.bindings.boundaries.arrivals.check_arrivals import (
    designs as arrival_cases,
)
from bench.cdc_structural.tasks.bindings.boundaries.check_labels import (
    cases as boundary,
)
from bench.cdc_structural.tasks.bindings.boundaries.check_labels import undriven
from bench.cdc_structural.tasks.bindings.branch_effects import (
    address_overlay,
    constant_index,
    dynamic_index,
    local_index,
    overlap,
    overlay,
    split,
)
from bench.cdc_structural.tasks.bindings.branch_effects import designs as branch_effects
from bench.cdc_structural.tasks.bindings.branch_effects.correlated import (
    designs as correlated,
)
from bench.cdc_structural.tasks.bindings.branch_effects.shared_updates import (
    designs as shared_updates,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words import designs as words
from bench.cdc_structural.tasks.bindings.branch_effects.words.copyout import (
    designs as copyout,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.mixed import (
    designs as mixed,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.runtime_read import (
    designs as runtime_read,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.toggle_cost import (
    designs as toggle_cost,
)
from bench.cdc_structural.tasks.bindings.branch_effects.words.unread import (
    designs as unread,
)
from bench.cdc_structural.tasks.bindings.branches import check_labels as branches
from bench.cdc_structural.tasks.bindings.check_labels import Task
from bench.cdc_structural.tasks.bindings.check_labels import cases as bindings
from bench.cdc_structural.tasks.bindings.effects import check_labels as effects
from bench.cdc_structural.tasks.bindings.flow.check_flow import cases as flow
from bench.cdc_structural.tasks.bindings.flow.check_flow import (
    counted_cases,
    dynamic_loop_cases,
    loop_cases,
    two_state_cases,
)
from bench.cdc_structural.tasks.bindings.predecessors import (
    check_labels as predecessors,
)
from bench.cdc_structural.tasks.bindings.references import check_labels as references
from bench.cdc_structural.tasks.bindings.temporaries.check_labels import (
    cases as temporary_cases,
)
from bench.cdc_structural.tasks.bounded.check_labels import cases
from bench.cdc_structural.tasks.constant_guards import check_labels as constants
from bench.cdc_structural.tasks.guard_domains import designs as guard_domains
from bench.cdc_structural.tasks.guard_domains.logic import designs as guard_logic
from bench.cdc_structural.tasks.guarded_capture import designs as guarded
from bench.cdc_structural.tasks.priority.check_labels import cases as priority
from bench.cdc_structural.tasks.routines import designs as routines
from bench.cdc_structural.tasks.stage_order import designs as order
from bench.cdc_structural.tasks.stage_order import readers
from bench.cdc_structural.tasks.temporary_coverage import designs as coverage
from bench.cdc_structural.tasks.temporary_coverage.final_value import (
    designs as final_values,
)
from bench.cdc_structural.tasks.temporary_coverage.parts import designs as parts


def verdicts(rtl, args=()):
    return sorted((r["source"], r["dest"], r["rule"], r["category"], r["sync_type"]) for r in analyze(BIN, rtl, args))


class BoundedTasks(unittest.TestCase):
    def check_routes(self, case, expected, local=False, *, alert_pairs=None, extra=()):
        if alert_pairs is None:
            alert_pairs = () if local else expected
        alerts = [(*key, "Ac_cdc01", "VIOLATION") for key in alert_pairs]
        for args in ((), ("--extended-checks",)):
            with self.subTest(name=case.name, args=args):
                rows, net = analyze(BIN, case.rtl, (*args, *extra, "--network-json"), graph=True)
                self.assertCountEqual([(r["source"], r["dest"], r["rule"], r["category"]) for r in rows], alerts)
                found = observe(net)
                self.assertEqual(set(found), set(expected))
                for pair, routes in found.items():
                    route, = routes
                    self.assertEqual(route["role"], expected[pair], pair)
                    self.assertTrue(route["path"] and route["lanes"] and route["complete"], pair)

    def check_branch_cases(self, family):
        for case in branches.cases(family):
            expected = {("top." + src, "top." + dst): role for dst, inputs in case.pin_roles.items()
                        for src, role in inputs.items() if role != "absent"}
            self.check_routes(case, expected)

    def check_word_sites(self, *sites):
        for site in sites:
            case = words.Sample(site)
            expected = {("top." + src, "top." + dst): role for dst, pins in case.pin_roles.items()
                        for src, role in pins.items() if role != "absent"}
            self.check_routes(case, expected)

    def test_repeated_task_writes_do_not_expand_untouched_lanes(self):
        for case in toggle_cost.cases():
            expected = {("top." + src, "top." + dst): role for dst, pins in case.pin_roles.items()
                        for src, role in pins.items() if role != "absent"}
            for extra in ((), ("--deep-tasks",)):
                self.check_routes(case, expected, extra=extra)

    def test_joining_branches_does_not_hide_an_unread_register(self):
        for case in unread.cases():
            for args in ((), ("--deep-tasks",)):
                with self.subTest(name=case.name, args=args):
                    rows = analyze(BIN, case.rtl, args)
                    self.assertEqual({(r["source"][4:], r["dest"][4:]) for r in rows if r["rule"] == "Ac_cdc01"},
                                     case.expected)
                    self.assertFalse([r for r in rows if r["rule"] == "Setup_task"])

    def test_a_routine_keeps_its_register_writes_in_every_form(self):
        for case in routines.cases():
            with self.subTest(name=case.name):
                rows = analyze(BIN, case.rtl, ())
                self.assertFalse([r for r in rows if r["rule"] == "Setup_task"])
                self.assertEqual({(r["source"][4:], r["dest"][4:]) for r in rows}, case.expected)

    def test_a_value_from_the_previous_call_is_never_silent(self):
        for case in routines.state_cases():
            with self.subTest(name=case.name):
                rows = analyze(BIN, case.rtl, ())
                notices = [r["task_limit"]["kind"] for r in rows if r["rule"] == "Setup_task"]
                found = {(r["source"][4:], r["dest"][4:]) for r in rows if r["rule"] != "Setup_task"}
                if case.site == "held_initial":  # Only an output argument, which is analyzed at the call.
                    self.assertEqual(notices, [])
                    self.assertLessEqual(case.expected, found)
                    continue
                self.assertEqual(notices, ["local_value"])
                self.assertLessEqual(found, case.expected)

    def test_a_routine_has_the_same_findings_as_its_body_in_the_block(self):
        for site in routines.ROLES:
            for args in ((), ("--extended-checks",), ("--sync-stages", "3"), ("--deep-tasks",)):
                found = {form: verdicts(routines.role(site, form), args)
                         for form in (None, *routines.FORMS)}
                for form in routines.FORMS:
                    with self.subTest(site=site, form=form, args=args):
                        self.assertEqual(found[form], found[None])

    def test_a_static_function_argument_keeps_its_inputs(self):
        for site, function in routines.ARGUMENTS.items():
            with self.subTest(site=site):
                rows = analyze(BIN, routines.argument(function), ())
                self.assertEqual({(r["source"], r["dest"]) for r in rows}, {("top.p", "top.q"), ("top.t", "top.q")})

    def test_a_register_write_in_an_argument_is_never_silent(self):
        for site, function in routines.WRITING_ARGUMENTS.items():
            with self.subTest(site=site):
                rows = analyze(BIN, routines.argument(function), ())
                self.assertEqual(len([r for r in rows if r["rule"] == "Setup_task"]), 1)
                self.assertLessEqual({(r["source"], r["dest"]) for r in rows if r["rule"] != "Setup_task"},
                                     {("top.p", "top.q"), ("top.t", "top.q"), ("top.t", "top.m")})

    def test_a_function_write_beside_any_task_is_never_silent(self):
        body = "function automatic logic f(input a, b); m <= b; return a; endfunction"
        output = "function automatic logic f(input a, b, output logic o); o = b; return a; endfunction"
        for function, task, call in (
            (output, "input logic x); q <= x;", "step(f(p, t, m));"),
            (body, "input logic x, output logic o); o = x;", "step(f(p, t), q);"),
            (body, "input logic x);", "step(f(p, t));"),
            (body, "input logic x);", "pkg::copy(f(p, t), q);"),
            (body, "input logic x);", "pkg::none(f(p, t));"),
            (output, "input logic x);", "pkg::none(f(p, t, m));"),
            (body, "input logic x);", "void'(pkg::same(f(p, t)));"),
        ):
            with self.subTest(call=call, task=task):
                rows = analyze(BIN, f"""package pkg;
                    task automatic copy(input logic x, output logic o); o = x; endtask
                    task automatic none(input logic x); endtask
                    function automatic logic same(input logic x); return x; endfunction
                endpackage
                module top(input logic src_clk, dst_clk, p_i, t_i, output logic q, r);
                    logic p, t, m;
                    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
                    {function}
                    task automatic step({task} endtask
                    always @(posedge dst_clk) {call}
                    always @(posedge dst_clk) r <= m;
                endmodule""", ())
                notice, = [r for r in rows if r["rule"] == "Setup_task"]
                self.assertEqual(notice["dest_line"], notice["source_line"])  # the argument, not the task

    def test_a_shift_register_can_be_an_argument(self):
        for site in routines.SHIFT_ARGUMENTS:
            for form in routines.FORMS:
                # A tap on the first stage must keep the violation.
                for tail in ("assign q = s[3];", "assign q = s[0];", "assign q = ^s;"):
                    with self.subTest(site=site, form=form, tail=tail):
                        self.assertEqual(verdicts(routines.shift(site, form, tail)), verdicts(routines.shift(tail=tail)))
        self.assertEqual(verdicts(routines.shift()), [("top.p", "top.s", "Ac_cdc01", "INFO", "n_ff")])

    def test_a_writing_function_is_never_silent(self):
        for site in routines.WRITING_PLACES:
            for blocking in (False, True):
                with self.subTest(site=site, blocking=blocking):
                    rows = analyze(BIN, routines.writing_place(site, blocking), ())
                    notice, = [r for r in rows if r["rule"] == "Setup_task"]
                    self.assertEqual((notice["task_limit"]["kind"], notice["source_line"]), ("unsupported", 6))

    def test_a_static_local_read_from_outside_is_never_silent(self):
        for form in ("task_static", "void_static"):
            head, tail, _ = routines.FORMS[form]
            for read in ("q <= step.v;", "if (step.v) q <= ~q;", "copy(step.v);"):
                with self.subTest(form=form, read=read):
                    rows = analyze(BIN, f"""module top(input logic src_clk, dst_clk, p_i, output logic q);
                        logic p;
                        always_ff @(posedge src_clk) p <= p_i;
                        {head} step(input logic x); static logic v; v = x; {tail}
                        task automatic copy(input logic x); q <= x; endtask
                        always @(posedge dst_clk) begin step(p); {read} end
                    endmodule""", ())
                    notice, = [r for r in rows if r["rule"] == "Setup_task"]
                    self.assertEqual((notice["task_limit"]["kind"], notice["dest"]), ("local_value", "top.step.v"))

    def test_a_second_writer_ends_a_divided_or_gated_clock(self):
        for site in ("divider", "reset_divider", "blocking_divider"):
            for form in (None, *routines.FORMS):
                with self.subTest(site=site, form=form):
                    alone = verdicts(routines.second_writer(site, form))
                    self.assertIn(("top.n", "top.q", "Ac_cdc01", "CAUTION", "none"), alone)
                    initial = verdicts(routines.second_writer(site, form, "initial g = 0;"))
                    self.assertEqual(initial, alone)
                for name, writer in routines.SECOND_WRITERS.items():
                    with self.subTest(site=site, form=form, writer=name):
                        self.assertIn(("top.n", "top.q", "Ac_cdc01", "VIOLATION", "none"),
                                      verdicts(routines.second_writer(site, form, writer)))
        for form in (None, *routines.FORMS):
            with self.subTest(form=form, site="latch_gate"):
                self.assertIn(("top.n", "top.q", "Ac_cdc01", "INFO", "none"),
                              verdicts(routines.second_writer("latch_gate", form)))
                self.assertIn(("top.n", "top.q", "Ac_cdc01", "VIOLATION", "none"),
                              verdicts(routines.second_writer("latch_gate", form,
                                                              "always @(posedge src_clk) s1 <= p;")))

    def test_only_a_writer_of_the_same_bit_ends_a_divided_clock(self):
        for table, category in ((routines.SINGLE_WRITERS, "CAUTION"), (routines.SHARED_BITS, "VIOLATION")):
            expected = ("top.n", "top.q", "Ac_cdc01", category, "none")
            for site, design in table.items():
                with self.subTest(site=site, category=category):
                    self.assertIn(expected, verdicts(routines.shared_divider(design)))

    def test_a_latch_gate_can_use_a_nonblocking_assignment(self):
        for form in (None, *routines.FORMS):
            with self.subTest(form=form):
                rtl = routines.role("latch_gate", form)
                self.assertEqual(rtl.count("s1 = "), 1)
                self.assertIn(("top.n", "top.q", "Ac_cdc01", "INFO", "none"), verdicts(rtl.replace("s1 = ", "s1 <= ")))

    def test_a_call_from_another_module_can_tap_the_first_stage(self):
        for site in routines.OUTSIDE_TAPS:
            with self.subTest(site=site):
                self.assertIn(("top.p", "top.u.s", "Ac_cdc05", "VIOLATION", "two_ff"),
                              verdicts(routines.outside_tap(site)))

    def test_a_shift_routine_can_be_tapped_from_another_module(self):
        for site in routines.OUTSIDE_SHIFTS:
            with self.subTest(site=site):
                rows = verdicts(routines.outside_shift(site), ("--sync-stages", "3"))
                self.assertIn("VIOLATION", [row[3] for row in rows if row[:2] == ("top.p", "top.u.s")])

    def test_printing_a_stage_does_not_end_a_synchronizer(self):
        for shift in ("{q, s} <= {s, p};", "s = {s[0], p}; q <= s[1];"):
            alone = verdicts(routines.observed_shift(shift))
            self.assertEqual({row[3] for row in alone}, {"INFO"})
            for observer in routines.OBSERVERS:
                with self.subTest(shift=shift, observer=observer):
                    rows = verdicts(routines.observed_shift(shift, observer))
                    self.assertEqual([row[:4] for row in rows if row[1] == "top.s"], [row[:4] for row in alone])

    def test_a_write_by_reference_is_never_silent(self):
        for value in ("peek(u) & step(crc, t)", "step(crc, t) & peek(u)", "step(crc, t)"):
            with self.subTest(value=value):
                rows = analyze(BIN, routines.ref_argument(value), ())
                found = {(r["source"], r["dest"]) for r in rows}
                self.assertTrue(("top.t", "top.crc") in found or ("top.cap", "task expansion") in found, found)

    def test_a_second_writer_of_a_gate_latch_can_glitch_the_clock(self):
        for form in (None, *routines.FORMS):
            with self.subTest(form=form):
                rows = verdicts(routines.second_writer("latch_gate", form, "always @(posedge src_clk) s1 <= p;"))
                self.assertIn(("top.g", "top.q", "Ac_cdc05", "VIOLATION", "none"), rows)

    def test_a_loss_in_one_instance_does_not_hide_another(self):
        rows = analyze(BIN, """interface ifc(input logic clk, d); logic s; always_ff @(posedge clk) s <= d;
                function automatic logic get(); return s; endfunction endinterface
            module cap #(parameter H = 0) (input logic clk, ifc b, output logic q);
                if (H) begin : g task automatic take(output logic o); while (b.s) o = w.get(); q <= 0; endtask end
                else begin : g task automatic take(output logic o); o = w.get(); endtask end
                virtual ifc w; initial w = b; logic v; always @(posedge clk) g.take(v);
            endmodule
            module top(input logic src_clk, dst_clk, d, output logic q, r);
                ifc i(src_clk, d); cap #(1) u0(dst_clk, i, q); cap #(0) u1(dst_clk, i, r);
            endmodule""", ())
        self.assertLessEqual({"top.u0.g.take", "top.u1.g.take"}, {r["source"] for r in rows})

    def test_a_call_beside_a_blocking_shift_can_read_the_first_stage(self):
        rtl = """module top(input logic src_clk, dst_clk, p_i, output logic q);
            logic p; logic [3:0] s; int c;
            always_ff @(posedge src_clk) p <= p_i;
            task automatic count(input logic a); if (a) c++; endtask
            always @(posedge dst_clk) begin count(s[0]); s = {s[2:0], p}; end
            assign q = s[3];
        endmodule"""
        self.assertIn(("top.p", "top.s", "Ac_cdc01", "VIOLATION", "none"), verdicts(rtl))

    def test_a_nested_routine_can_get_the_shift_register(self):
        rtl = routines.shift("register", "task_automatic").replace(
            "always_ff @(posedge dst_clk) step(s, p);",
            "task automatic outer(input logic d); step(s, d); endtask always_ff @(posedge dst_clk) outer(p);")
        self.assertIn("outer(p)", rtl)
        self.assertEqual(verdicts(rtl), verdicts(routines.shift()))

    def test_a_static_local_can_hold_the_first_stage(self):
        rtl = routines.shift(tail="""assign q = s[3]; logic h, z;
            task static keep(); logic v; h <= p; v = s[0]; endtask
            always @(posedge dst_clk) keep();
            always @(posedge dst_clk) z <= keep.v;""")
        self.assertIn(("top.p", "top.s", "Ac_cdc01", "VIOLATION", "two_ff"), verdicts(rtl, ("--sync-stages", "3")))

    def test_a_loss_outside_the_module_or_routine_has_one_notice(self):
        for site, (declared, run, kind) in routines.LOST_OUTSIDE.items():
            with self.subTest(site=site):
                rows = analyze(BIN, routines.outside(declared, run), ())
                self.assertEqual([r["task_limit"]["kind"] for r in rows if r["rule"] == "Setup_task"], [kind])

    def test_no_notice_when_nothing_is_lost(self):
        for site, run in routines.NOTHING_LOST.items():
            with self.subTest(site=site):
                rows = analyze(BIN, routines.outside("", run), ())
                self.assertEqual([r for r in rows if r["rule"] == "Setup_task"], [])

    def test_one_static_read_in_many_instances_has_one_notice(self):
        rows = analyze(BIN, """module reader(input logic c); logic q; always @(posedge c) q <= top.step.v; endmodule
            module top(input logic src_clk, dst_clk, t_i);
                logic t;
                always_ff @(posedge src_clk) t <= t_i;
                task step(input logic x); static logic v; v = x; endtask
                always @(posedge dst_clk) step(t);
                reader u[3:0](.c(dst_clk));
            endmodule""", ())
        self.assertEqual(len([r for r in rows if r["rule"] == "Setup_task"]), 1)

    def test_an_initial_block_needs_no_expansion_notice(self):
        rows = analyze(BIN, """module sub; logic z; function void store(input logic x); z = x; endfunction endmodule
            module top(input logic src_clk, dst_clk, p_i, output logic q);
                logic p; sub u();
                always_ff @(posedge src_clk) p <= p_i;
                always_ff @(posedge dst_clk) q <= p;
                initial begin u.store(0); #5 u.store(1); end
                final u.store(0);
            endmodule""", ())
        self.assertEqual([(r["source"], r["dest"]) for r in rows], [("top.p", "top.q")])

    def test_an_output_only_depends_on_the_selected_input_bit(self):
        for head, tail, _ in routines.FORMS.values():
            with self.subTest(head=head):
                rows = analyze(BIN, f"""module top(input logic src_clk, dst_clk, p_i, t_i, output logic [1:0] z);
                    logic p, t;
                    always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
                    {head} pick(input logic [1:0] d, output logic o); o = d[1]; {tail}
                    always_ff @(posedge dst_clk) pick({{p, t}}, z[0]);
                endmodule""", ())
                self.assertEqual([(r["source"], r["dest"]) for r in rows], [("top.p", "top.z[0]")])

    def test_a_routine_outside_the_module_is_never_silent(self):
        store = "function automatic void store(ref logic o, input logic x); o = x; endfunction"
        for outside, call in (
            (store, "store(q, p);"),
            (f"package pkg; {store} endpackage", "pkg::store(q, p);"),
            ("module sub; logic z; task store(input logic x); z <= x; endtask endmodule", "u.store(p);"),
            ("interface bus; logic z; function void store(input logic x); z <= x; endfunction endinterface",
             "u.store(p);"),
            ("", "void'(value(p));"),
            ("package pkg; logic z; task store(input logic x); z <= x; endtask endpackage", "pkg::store(p);"),
            ("logic z; task store(input logic x); z <= x; endtask", "store(p);"),
        ):
            with self.subTest(call=call, outside=outside[:9]):
                inst = {"mod": "sub u();", "int": "bus u();"}.get(outside[:3], "")
                rows = analyze(BIN, f"""{outside}
                    module top(input logic src_clk, dst_clk, p_i, output logic q);
                        logic p; {inst}
                        always_ff @(posedge src_clk) p <= p_i;
                        function automatic logic value(input logic x); q <= x; return x; endfunction
                        always @(posedge dst_clk) {call}
                    endmodule""", ())
                self.assertEqual([r["task_limit"]["kind"] for r in rows if r["rule"] == "Setup_task"],
                                 ["unsupported"])

    def test_an_unwritten_lane_costs_no_extra_depth(self):
        rtl = """module top(input logic src_clk, dst_clk, t_i, u_i, output logic q, output logic [3:0] a);
            logic t, u;
            always_ff @(posedge src_clk) begin t <= t_i; u <= u_i; end
            task automatic step(input logic x, y);
                a[0] = x; a[2] = y; q <= (x ^ (x ^ (x ^ (x ^ (x ^ (x ^ (x ^ ^a)))))));
            endtask
            always_ff @(posedge dst_clk) step(t, u);
        endmodule"""
        rows = analyze(BIN, rtl, ())
        self.assertEqual({(r["source"], r["dest"]) for r in rows},
                         {("top." + s, "top." + d) for s in "tu" for d in "aq"})

    def test_task_reads_a_word_through_a_runtime_index(self):
        # The caller also writes the word, so score the two sampled outputs.
        for case in runtime_read.cases():
            expected = {("top." + s, "top." + d) for _, s, d, _, _, role, _ in case.labels if role != "absent"}
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=case.name, args=args):
                    rows, net = analyze(BIN, case.rtl, (*args, "--network-json"), graph=True)
                    self.assertFalse([r for r in rows if r["rule"] == "Setup_task"])
                    self.assertEqual({(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"}, expected)
                    roles = {("top." + s, "top." + d): role for _, s, d, _, _, role, _ in case.labels}
                    for pair, routes in observe(net).items():
                        self.assertEqual({r["role"] for r in routes}, {roles[pair]}, pair)

    def test_a_runtime_index_keeps_what_the_call_fixes(self):
        rtl = """module top(input logic src_clk, dst_clk, input logic [5:0] d, output logic q);
            logic p, t, u, v, i1, i0; localparam logic [1:0] P = 1;
            always_ff @(posedge src_clk) {{p, t, u, v, i1, i0}} <= d;
            task automatic step(input logic [1:0] n, input logic [3:0] w); q <= {read}; endtask
            always_ff @(posedge dst_clk) step({index}, {{p, t, u, v}});
        endmodule"""
        for read, index, expected in (
            ("w[n]", "P", {"u": "data"}),
            ("w[n + 2'd1]", "P", {"t": "data"}),
            ("|w[n +: 2]", "P", {"u": "data", "t": "data"}),
            ("w[n]", "{i1, i0}", dict.fromkeys("ptuv", "data") | {"i1": "control", "i0": "control"}),
        ):
            with self.subTest(read=read, index=index):
                _, net = analyze(BIN, rtl.format(read=read, index=index), ("--network-json",), graph=True)
                self.assertEqual({s[4:]: {r["role"] for r in routes} for (s, _), routes in observe(net).items()},
                                 {s: {role} for s, role in expected.items()})
        rows, net = analyze(BIN, rtl.format(read="w[n & 2'b10]", index="{i1, i0}"), ("--network-json",), graph=True)
        self.assertNotIn("top.i0", {s for s, _ in observe(net)})
        self.assertIn(("top.i1", "top.q"), {(r["source"], r["dest"]) for r in rows if r["rule"] == "Ac_cdc01"})

    def test_a_task_that_cannot_be_expanded_is_never_silent(self):
        rtl = """module top(input logic src_clk, dst_clk, p_i, t_i, output logic q);
            logic p, t; logic [1:0] a;
            always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
            task automatic step(input logic c, x);
                a[0] = x;
                if (c) a[1] = x; else a[x] = c;
                q <= a[0];
            endtask
            always_ff @(posedge dst_clk) step(p, t);
        endmodule"""
        for args in ((), ("--deep-tasks",)):
            with self.subTest(args=args):
                row, = (r for r in analyze(BIN, rtl, args) if r["rule"] == "Setup_task")
                self.assertEqual((row["task_limit"], row["source"]), ({"kind": "unsupported"}, "top.step"))
                self.assertEqual((row["source_line"], row["dest_line"]), (9, 6))
                self.assertIn("may be missing", row["rationale"])
        # The writes can also be in a task that this one calls.
        nested = rtl.replace("task automatic step(input logic c, x);", "task automatic inner(input logic c, x);").replace(
            "endtask", "endtask\n task automatic step(input logic c, x); inner(c, x); endtask")
        self.assertEqual([r["source"] for r in analyze(BIN, nested, ()) if r["rule"] == "Setup_task"], ["top.step"])
        # No call-site analysis covers a write through a ref argument.
        by_ref = rtl.replace("input logic c, x);", "input logic c, x, ref logic [1:0] r);").replace(
            "a[0] = x;", "logic l; r = {x, x};").replace(
            "if (c) a[1] = x; else a[x] = c;", "case (c) 1: r = {c, c}; default: l = x; endcase").replace(
            "q <= a[0];", "").replace("step(p, t);", "step(p, t, a);")
        self.assertEqual([r["source"] for r in analyze(BIN, by_ref, ()) if r["rule"] == "Setup_task"], ["top.step"])

    def test_an_unsupported_task_with_only_outputs_needs_no_notice(self):
        rtl = """module top(input logic src_clk, dst_clk, p_i, t_i, output logic q);
            logic p, t;
            always_ff @(posedge src_clk) begin p <= p_i; t <= t_i; end
            task automatic step(input logic c, x, output logic r);
                logic [1:0] w;
                w = 2'b00;
                if (c) w[1] = x; else w[x] = c;
                r = w[1];
            endtask
            always_ff @(posedge dst_clk) step(p, t, q);
        endmodule"""
        rows = analyze(BIN, rtl, ())
        self.assertFalse([r for r in rows if r["rule"] == "Setup_task"])
        self.assertEqual({(r["source"], r["dest"]) for r in rows}, {("top.p", "top.q"), ("top.t", "top.q")})

    def test_task_writes_distinct_words_before_the_two_captures(self):
        self.check_word_sites("shared", "full", "case", "binary", "old_guard", "old_rhs",
                              "input", "local", "inline", "same", "nba")

    def test_blocking_read_shows_why_the_first_name_is_not_a_registered_stage(self):
        for case in order.cases():
            with self.subTest(site=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                row, = rows
                writes = [s for s in map(json.loads, net.steps) if s["op"] == "blocking"]
                if case.stages == 2:
                    self.assertNotIn("blocking_read", row)
                    self.assertEqual(writes, [])
                    continue
                lines = case.rtl.splitlines()
                detail = row["blocking_read"]
                self.assertEqual(detail["signal"], "top.stage1")
                self.assertEqual((detail["write_file"], detail["read_file"]), ("top.sv", "top.sv"))
                self.assertLess(detail["write_line"], detail["read_line"])
                for site in ("write", "read"):
                    line = lines[detail[site + "_line"] - 1]
                    self.assertTrue(line[detail[site + "_column"] - 1:].startswith("stage1"), line)
                self.assertIn("same edge", row["rationale"])
                self.assertIn("top.stage1", row["rationale"])
                self.assertTrue(writes)
                for step in writes:
                    self.assertEqual((step["name"], step["file"], step["line"]),
                                     ("top.stage1", "top.sv", detail["write_line"]))

    def test_conditional_or_ambiguous_writes_do_not_claim_a_blocking_bypass(self):
        rtl = order.Sample("blocking", "write_first").rtl
        for text in ("if (src_i) stage1 = src;", "if (src_i) stage1 = src; else stage1 = ~src;",
                     "stage1 = src; if (src_i) stage1 = ~src;",
                     "stage1 = src; stage2 <= ~src;"):
            with self.subTest(text=text):
                rows, net = analyze(BIN, rtl.replace("stage1 = src;", text), ("--network-json",), graph=True)
                self.assertTrue(rows)
                self.assertTrue(all("blocking_read" not in row for row in rows))
                self.assertNotIn("blocking", {json.loads(s)["op"] for s in net.steps})

    def test_split_writes_only_retain_state_when_a_bit_can_survive(self):
        for case in coverage.cases():
            with self.subTest(name=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                words = {name[4:] for name in net.names if name in ("top.a", "top.b")}
                self.assertEqual(words, case.required)
                self.assertFalse(any(r["dest"] == "top.b" for r in rows))
                if not words:
                    self.assertCountEqual([(r["source"], r["dest"], r["category"]) for r in rows],
                                          [("top.u", "top.q", "VIOLATION"), ("top.t", "top.snapshot", "VIOLATION")])
                else:
                    self.assertIn(("top.p", "top.a"), observe(net))

    def test_bound_task_guards_keep_only_observable_drivers_on_every_output(self):
        for case, tables in constants.labels(constants.cases()).items():
            expected = {("top." + src, "top." + dst): "data" for dst, table in tables.items()
                        for src, used in zip(("src", "here"), constants.live(table), strict=True) if used}
            self.check_routes(case, expected, alert_pairs=[p for p in expected if p[0] == "top.src"])

    def test_bound_task_guards_use_each_call_site_and_preserve_dynamic_control(self):
        case = next(c for c in constants.cases() if c.form == "swap" and c.state == "x")
        first = "choose_swap(1'bx, src, here, dto, dto_b);"
        rtl = case.rtl.replace("dto, dto_b);", "dto, dto_b, next0, next1);", 1)
        for arg, sources in (("1'b1", ("src", "here")), ("1'bz", ("here", "src")), ("here", None)):
            block = f"begin {first} choose_swap({arg}, src, here, next0, next1); end"
            expected = {("top.here", "top.dto"): "data", ("top.src", "top.dto_b"): "data"}
            for i in range(2):
                if sources:
                    expected["top." + sources[i], "top.next" + str(i)] = "data"
                else:
                    expected["top.here", "top.next" + str(i)] = "both"
                    expected["top.src", "top.next" + str(i)] = "data"
            with self.subTest(arg=arg):
                _, net = analyze(BIN, rtl.replace(first, block), ("--network-json",), graph=True)
                self.assertEqual({p: v[0]["role"] for p, v in observe(net).items()}, expected)

    def test_partial_reads_only_keep_bits_needed_from_a_prior_edge(self):
        for case in parts.cases():
            pins = {("top." + src, "top." + dst): "data" for dst, sources in case.pins.items() for src in sources}
            self.check_routes(case, pins, alert_pairs=[pair for pair in pins if pair[0] != "top.a"])

    def test_partial_reads_respect_fixed_ranges_and_unwritten_indices(self):
        sample = parts.Sample("split").rtl
        for fragment, replacement, held in (
            ("a[1:0]", "a[0 +: 2]", False), ("a[1:0]", "a[1 -: 2]", False),
            ("a[1:0]", "a[1:0] ^ a[2]", True), ("a[1:0]", "a", True),
            ("a[1:0]", "a[{p,t}]", True), ("a[1:0]", "a[a[2]]", True),
            ("a[1] = t;", "if (p) a[1] = t;", True), ("a[1] = t;", "a[p] = t;", True),
            ("a[1] = t;", "a[1] ^= t;", True), ("a[1] = t;", "a[1] <= t;", True),
        ):
            with self.subTest(replacement=replacement):
                rtl = sample.replace(fragment, replacement)
                self.assertNotEqual(rtl, sample)
                _, net = analyze(BIN, rtl, ("--network-json",), graph=True)
                self.assertEqual("top.a" in net.names, held)
                self.assertEqual(("top.a", "top.q") in observe(net), held)

    def check_final_inputs(self, width):
        for case in final_values.cases():
            if case.width != width:
                continue
            pins = {("top." + src, "top." + dst): role for dst, inputs in case.pin_roles.items()
                    for src, role in inputs.items() if role != "absent"}
            self.check_routes(case, pins)

    def test_final_inputs_differ_from_a_snapshot_before_a_choice(self):
        self.check_final_inputs(1)

    def test_final_inputs_include_only_live_written_bits(self):
        self.check_final_inputs(2)

    def test_final_inputs_respect_overlaps_controls_and_queued_updates(self):
        rtl = final_values.Sample("union_one").rtl
        for body, expected in (
            ("if (v) q[0]=p;", ("puv", "t")),
            ("if (v) q[0]=p; else q[0]=t;", ("ptv", "t")),
            ("q[0]=q[0]^p;", ("pu", "t")),
            ("q[0]=q[1];", ("t", "t")),
            ("q[0]=p; q[1]=q[0];", ("p", "p")),
            ("q[0]=p; q[0]=v;", ("v", "t")),
            ("q[0]<=p;", ("p", "t")),
            ("q[0]<=p; q[0]=v;", ("p", "t")),
            ("q[0]=p; q[0]<=v;", ("v", "t")),
            ("q[0]=p; q[1]=q[0]^v;", ("p", "pv")),
        ):
            with self.subTest(body=body):
                text = rtl.replace("q[0] = p;", body)
                self.assertNotEqual(text, rtl)
                _, net = analyze(BIN, text, ("--network-json",), graph=True)
                lanes = {(dst, bit): set() for dst in ("top.q", "top.snapshot") for bit in range(2)}
                for (src, dst), paths in observe(net).items():
                    for path in paths:
                        self.assertTrue(path["lanes"])
                        for lane in path["lanes"]:
                            for bit in range(*lane["dest"]):
                                lanes[dst, bit].add(src[4:])
                for i in range(2):
                    self.assertEqual(lanes["top.q", i], set(expected[i]))
                    self.assertEqual(lanes["top.snapshot", i], set("ut"[i]))

    def test_final_inputs_cannot_drop_a_lane_for_a_dynamic_write(self):
        text = final_values.Sample("union_one").rtl.replace("q[0] = p;", "q[v] = p;")
        _, net = analyze(BIN, text, ("--network-json",), graph=True)
        self.assertEqual({src for src, dst in observe(net) if dst == "top.q"},
                         {"top.p", "top.t", "top.u", "top.v"})

    def test_final_inputs_discard_a_seed_only_on_every_branch(self):
        rtl = final_values.Sample("ifelse").rtl
        for body, kept in (
            ("case (p) 0: q=u; default: q=v; endcase", False),
            ("case (p) 0: q=u; endcase", True),
            ("if (p) begin if (v) q=u; else q=p; end else q=v;", False),
            ("if (p) begin if (v) q=u; end else q=v;", True),
            ("if (p) q=u; else if (v) q=p;", True),
            ("if (p) q=u; else q=q^v;", True),
            ("if (q) q=u; else q=v;", True),
            ("if (p) q<=u; else q<=v;", False),
            ("if (p) q<=u;", True),
        ):
            with self.subTest(body=body):
                src = rtl.replace("if (p) q = u; else q = v;", body)
                self.assertNotEqual(src, rtl)
                _, net = analyze(BIN, src, ("--network-json",), graph=True)
                pins = observe(net)
                self.assertIn(("top.t", "top.snapshot"), pins)
                self.assertEqual(("top.t", "top.q") in pins, kept)
                if body.startswith("if (q)"):
                    self.assertEqual(pins["top.t", "top.q"][0]["role"], "control")

    def test_an_earlier_blocking_value_reaches_a_read_without_reaching_final_q(self):
        template = """module top(input logic s, r, d, e, en, output logic q, snapshot);
    logic a, b;
    always_ff @(posedge s) begin a <= d; b <= e; end
    always @(posedge r) begin
        STMT
    end
endmodule"""
        for first, last, expected, sampled in (
            ("q = a;", "q = b;", "b", "a"),
            ("q = a;", "if (en) q = b;", "ab", "a"),
            ("q = a;", "q = ~q;", "a", "a"),
            ("q = a;", "q = en ? b : q;", "ab", "a"),
            ("q = a;", "q <= b;", "b", "a"),
            ("q <= a;", "q = b;", "a", "q"),
            ("q <= a;", "if (en) q = b;", "a", "q"),
            ("if (en) q <= a;", "q = b;", "ab", "q"),
        ):
            with self.subTest(first=first, last=last):
                text = template.replace("STMT", f"{first} snapshot <= q; {last}")
                rows, net = analyze(BIN, text, ("--network-json",), graph=True)
                routes = {("top." + src, "top.q") for src in expected}
                routes.add(("top." + sampled, "top.snapshot"))
                self.assertEqual(set(observe(net)), routes)
                self.assertEqual({(r["source"], r["dest"]) for r in rows},
                                 {pair for pair in routes if pair[0] != "top.q"})

    def test_task_reader_counts_use_only_the_registers_that_sample_the_value(self):
        for case in readers.cases():
            with self.subTest(name=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                row, = rows
                category = ("CAUTION", "Ac_cdc04") if case.width > 1 else ("INFO", "Ac_cdc01")
                risk = ("VIOLATION", "Ac_cdc05") if case.repeated else category
                self.assertEqual((row["category"], row["rule"], row["sync_type"]), (*risk, "two_ff"))
                self.assertNotIn("could not tell", row["recommendation"])
                self.assertNotIn("top.t", net.names)
                route, = observe(net)[("top.s", "top.z")]
                self.assertTrue(route["complete"])
                actual = []
                for lane in route["lanes"]:
                    self.assertIn(lane["kind"], ("aligned", "broadcast"))
                    for i, z in enumerate(range(*lane["dest"])):
                        actual.append((z, lane["source"][0] + (0 if lane["kind"] == "broadcast" else i)))
                self.assertCountEqual(actual, [(i, src) for i, src in enumerate(case.pins) if src is not None])

    def test_task_reader_retains_the_old_value_when_read_before_assignment(self):
        for case in readers.cases():
            if case.pattern != "place":
                continue
            with self.subTest(form=case.form):
                body = case.rtl.replace("        z <= t;\n", "").replace("begin\n", "begin\n        z <= t;\n")
                _, net = analyze(BIN, body, ("--network-json",), graph=True)
                self.assertEqual(set(observe(net)), {("top.a", "top.s"), ("top.s", "top.t"), ("top.t", "top.z")})

    def test_blocking_exchange_does_not_store_overwritten_inputs(self):
        for case in coverage.cases():
            if not case.drivers:
                continue
            with self.subTest(name=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                pins = {("top." + src, "top.a"): bit for bit, src in enumerate(case.drivers)}
                found = {pair: paths for pair, paths in observe(net).items() if pair[1] == "top.a"}
                self.assertEqual(found.keys(), pins.keys())
                for pair, bit in pins.items():
                    route, = found[pair]
                    self.assertEqual(route["role"], "data")
                    self.assertEqual(route["lanes"], [{"source": [0, 1], "dest": [bit, bit + 1], "kind": "aligned"}])
                expected = {"top.t", "top.p"} if case.cause == "guard" else set()
                self.assertEqual({r["source"] for r in rows if r["dest"] == "top.snapshot"}, expected)

    def test_split_writes_keep_observable_or_incompletely_assigned_storage(self):
        sample = coverage.Sample("split_task").rtl
        for change, target in (("a[1] = t;", "a[0] = t;"), ("a[1] = t;", "a[p] = t;"),
                               ("a[1] = t;", "a[1] ^= t;"), ("a[1] = t;", "if (p) a[1] = t;"),
                               ("endmodule", "logic tap; always_ff @(posedge src_clk) tap <= a[1]; endmodule")):
            with self.subTest(target=target):
                text = sample.replace(change, target)
                self.assertNotEqual(text, sample)
                _, net = analyze(BIN, text, ("--network-json",), graph=True)
                self.assertIn("top.a", net.names)

    def test_stage_count_depends_on_the_value_seen_at_the_read(self):
        for case in order.cases():
            with self.subTest(site=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                row, = rows
                first = "top.stage1" if case.stages == 2 else "top.stage2"
                self.assertEqual((row["source"], row["dest"]), ("top.src", first))
                expected = {("top.src", first): "data"}
                if case.guarded:
                    expected["top.sel", first] = "control"
                if case.stages == 2:
                    expected[first, "top.stage2"] = "data"
                    self.assertEqual((row["category"], row["sync_type"], row["sync_stages"]),
                                     ("INFO", "two_ff", 2))
                else:
                    self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))
                self.assertEqual({pair: paths[0]["role"] for pair, paths in observe(net).items()}, expected)

    def test_task_and_inline_gates_have_the_same_capture_role(self):
        template = """module top(input logic s, d, a, b, output logic q2);
    logic q1, src, sel;
    task automatic cap(input logic c, x, output logic r);
        if (c) r = x; else r = 0;
    endtask
    always_ff @(posedge s) src <= a;
    always_ff @(posedge d) sel <= b;
    always_ff @(posedge d) STMT
    always_ff @(posedge d) q2 <= q1;
endmodule"""
        for stmt in ("if (sel) q1 <= src; else q1 <= 0;", "cap(sel, src, q1);", "q1 <= sel ? src : 1'b0;",
                     "q1 <= sel ? src : 0;", "q1 <= sel ? 1'b1 : src;"):
            with self.subTest(stmt=stmt):
                rows, net = analyze(BIN, template.replace("STMT", stmt), ("--network-json",), graph=True)
                row, = rows
                self.assertEqual((row["category"], row["sync_type"], row["capture_conditions"]),
                                 ("INFO", "two_ff", ["sel"]))
                self.assertNotIn("hold_check", row)
                paths = observe(net)
                self.assertEqual(paths[("top.src", "top.q1")][0]["role"], "data")
                self.assertEqual(paths[("top.sel", "top.q1")][0]["role"], "control")

    def test_guarded_capture_requires_the_selector_in_the_sampling_domain(self):
        for case in guarded.cases():
            with self.subTest(site=case.site):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                expected = {"top.src"}
                if case.selector_clock != "dst_clk":
                    expected.add("top.sel")
                if "other" in case.roles:
                    expected.add("top.other")
                self.assertEqual({r["source"] for r in rows}, expected)
                self.assertEqual(len(rows), len(expected))
                for row in rows:
                    result = row["category"], row["sync_type"]
                    self.assertEqual(result, ("INFO", "two_ff") if case.candidate else ("VIOLATION", "none"))
                actual = {src[4:]: paths[0]["role"] for (src, dst), paths in observe(net).items()
                          if dst == "top.stage1"}
                self.assertEqual(actual, case.roles)

    def test_guard_domain_depends_on_the_selector_edge_in_every_form(self):
        for case in chain(guard_domains.cases(), (replace(c, via_wire=True) for c in guard_domains.cases())):
            with self.subTest(name=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                local = case.selector_clock == "dst_clk" and case.selector_edge == "posedge"
                self.assertCountEqual([r["source"] for r in rows], ["top.src"] if local else ["top.src", "top.sel"])
                data, = (row for row in rows if row["source"] == "top.src")
                expected = ("INFO", "two_ff") if local else ("VIOLATION", "none")
                self.assertEqual((data["category"], data["sync_type"]), expected)
                self.assertEqual(data["capture_conditions"], ["enable" if case.via_wire else "sel"])
                connections = observe(net)
                for name, role in (("src", "data"), ("sel", "control")):
                    route, = connections[("top." + name, "top.stage1")]
                    self.assertEqual((route["role"], route["complete"]), (role, True))
                if local:
                    self.assertNotIn("capture_selector", data)
                else:
                    gate, = (row for row in rows if row["source"] == "top.sel")
                    selector = data["capture_selector"]
                    self.assertEqual((selector["signal"], selector["clock"], selector["edge"]),
                                     ("top.sel", case.selector_clock, case.selector_edge))
                    self.assertEqual((selector["receiver_clock"], selector["receiver_edge"]), ("dst_clk", "posedge"))
                    self.assertEqual(selector["reason"], "edge" if case.domain == "dst_neg" else "domain")
                    self.assertTrue(selector["driver_file"].endswith("top.sv"))
                    driver = case.rtl.splitlines()[selector["driver_line"] - 1]
                    self.assertIn("sel <= sel_i;", driver)
                    self.assertNotIn("capture_selector", gate)
                    self.assertEqual(gate["category"], "CAUTION" if case.domain == "dst_neg" else "VIOLATION")
                    for clue in ("top.sel", f"{case.selector_edge} {case.selector_clock}", "posedge dst_clk"):
                        self.assertIn(clue, data["rationale"])

    def test_guard_logic_checks_the_clock_of_each_computed_control(self):
        for case in guard_logic.cases():
            if case.site not in ("inline_if", "inline_case") or case.kind in ("on", "off", "external"):
                continue
            with self.subTest(name=case.name):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                data, = (r for r in rows if r["source"] == "top.src")
                foreign = {"remote_inv": "sel", "opposite_inv": "sel",
                           "mixed": "other", "low_bit": "other"}.get(case.kind)
                if not foreign:
                    self.assertEqual((data["category"], data["sync_type"]), ("INFO", "two_ff"))
                    self.assertNotIn("capture_selector", data)
                    continue
                signal = "top." + foreign
                gate, = (r for r in rows if r["source"] == signal)
                opposite = case.kind == "opposite_inv"
                self.assertEqual(gate["category"], "CAUTION" if opposite else "VIOLATION")
                route, = observe(net)[(signal, "top.stage1")]
                self.assertEqual((route["role"], route["complete"]), ("control", True))
                self.assertEqual((data["category"], data["sync_type"]), ("VIOLATION", "none"))
                selector = data["capture_selector"]
                self.assertEqual(selector["signal"], signal)
                self.assertEqual(selector["reason"], "edge" if opposite else "domain")
                self.assertIn(f"{foreign} <= {foreign}_i;", case.rtl.splitlines()[selector["driver_line"] - 1])

    def test_guard_logic_distinguishes_rtl_masks_from_an_sgdc_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "mode.sgdc")
            path.write_text("current_design top\nclock -name src_clk -domain A -period 11\n"
                            "clock -name dst_clk -domain B -period 10\nclock -name ctrl_clk -domain C -period 9\n"
                            "set_case_analysis -name test_i -value 0\n")
            for site, mode in product(("inline_if", "inline_case"), (False, True)):
                with self.subTest(site=site, mode=mode):
                    rtl = guard_logic.Sample(site, "masked_and", True).rtl.replace("src_i,", "src_i, test_i,")
                    if mode:
                        rtl = rtl.replace("other & '0", "other & {2{test_i}}" if site == "inline_case"
                                          else "other & test_i")
                    rows, _ = analyze(BIN, rtl, ("--sgdc", str(path), "--network-json"), graph=True)
                    data, = (r for r in rows if r["source"] == "top.src")
                    control, = (r for r in rows if r["source"] == "top.other")
                    self.assertEqual(control["hold_check"]["path_exclusion"], "control_simplified")
                    if mode:
                        self.assertNotEqual(data["sync_type"], "two_ff")
                        self.assertIn("top.test_i", " ".join(data["hold_check"]["assumptions"]))
                    else:
                        self.assertEqual((data["category"], data["sync_type"]), ("INFO", "two_ff"))
                        self.assertNotIn("capture_selector", data)

    def test_a_redundant_guard_can_still_gate_the_clock_of_the_receiver(self):
        base = guard_logic.Sample("inline_if", "masked_and", True).rtl
        guard = "tap = (sel | (other & '0))"
        self.assertIn(guard, base)
        absorbed = base.replace(guard, "tap = (sel | (sel & other))")
        split = base.replace(guard, "tap = ((sel & other) | (sel & ~other))")

        def clocked(clock):
            head, tail = absorbed.rsplit("always_ff @(posedge dst_clk)", 1)
            return f"{head}wire gclk = {clock};\n    always_ff @(posedge gclk){tail}"

        def reset(by):
            head, tail = absorbed.rsplit("always_ff @(posedge dst_clk) begin", 1)
            body, end = tail.split("    end\n    assign q", 1)
            return (f"{head}always_ff @(posedge dst_clk or negedge {by}) if (!{by}) begin stage1 <= 0; stage2 <= 0; end"
                    f" else begin{body}    end\n    assign q{end}")

        # Both legs of `split` carry other, so it can glitch. A reset from
        # other keeps its own finding and does not select the data.
        for name, rtl, conflict in (("absorbed", absorbed, False), ("split", split, True),
                                    ("and", clocked("dst_clk & other"), True),
                                    ("mux", clocked("other ? dst_clk : ~dst_clk"), True),
                                    ("buffer", clocked("dst_clk"), False), ("reset", reset("other"), False)):
            with self.subTest(name=name):
                rows = analyze(BIN, rtl, ())
                data, = (r for r in rows if r["source"] == "top.src")
                self.assertEqual((data["category"], data["sync_type"]),
                                 ("VIOLATION", "none") if conflict else ("INFO", "two_ff"))
                self.assertEqual(data.get("capture_selector", {}).get("signal"), "top.other" if conflict else None)
                if name in ("split", "reset"):
                    self.assertTrue(any(r["source"] == "top.other" and r["category"] == "VIOLATION" for r in rows))

    def test_an_asynchronous_load_is_not_a_reset(self):
        for name, body, conflict in (
                ("load", "if (other) stage1 <= src; else if (sel) stage1 <= src; else stage1 <= 0;", True),
                ("same", "if (other) stage1 <= src; else stage1 <= src;", True),
                ("clear", "if (other) stage1 <= 0; else if (sel) stage1 <= src; else stage1 <= 0;", False),
                ("set", "if (other) stage1 <= 1; else if (sel) stage1 <= src; else stage1 <= 0;", False)):
            with self.subTest(name=name):
                rtl = f"""module top(input logic src_clk, dst_clk, ctrl_clk, src_i, sel_i, other_i, output logic q);
                    logic src, sel, other, stage1;
                    always_ff @(posedge src_clk) src <= src_i;
                    always_ff @(posedge dst_clk) sel <= sel_i;
                    always_ff @(posedge ctrl_clk) other <= other_i;
                    always_ff @(posedge dst_clk or posedge other) {body}
                    always_ff @(posedge dst_clk) q <= stage1;
                endmodule"""
                data, = (r for r in analyze(BIN, rtl, ()) if r["source"] == "top.src")
                self.assertEqual(data["sync_type"], "none" if conflict else "two_ff")
                self.assertEqual(data.get("capture_selector", {}).get("signal"), "top.other" if conflict else None)

    def test_a_masked_bit_does_not_stand_for_the_other_bits_of_its_word(self):
        base = guard_logic.Sample("inline_if", "masked_and", True).rtl
        old = "    logic other;\n    always_ff @(posedge ctrl_clk) other <= other_i;\n"
        self.assertIn(old, base)
        for live, guard, selector in (("dst_clk", "sel | other[1] | (other[0] & '0)", None),
                                      ("ctrl_clk", "(sel & other[1]) | (other[0] & '0)", "top.other[1]")):
            with self.subTest(live=live):
                rtl = base.replace(old, "    logic [1:0] other;\n"
                                   "    always_ff @(posedge ctrl_clk) other[0] <= other_i;\n"
                                   f"    always_ff @(posedge {live}) other[1] <= other_i;\n")
                rtl = rtl.replace("(sel | (other & '0))", guard)
                data, = (r for r in analyze(BIN, rtl, ()) if r["source"] == "top.src")
                self.assertEqual(data["sync_type"], "none" if selector else "two_ff")
                self.assertEqual(data.get("capture_selector", {}).get("signal"), selector)

    def test_masked_guards_do_not_depend_on_the_number_of_receivers(self):
        rtl = """module top(input logic src_clk, dst_clk, ctrl_clk, src_i, sel_i, other_i, output logic [599:0] q);
            logic src, sel; wire zero = 1'b0; wire [63:0] m;
            always_ff @(posedge src_clk) src <= src_i;
            always_ff @(posedge dst_clk) sel <= sel_i;
            for (genvar j = 0; j < 64; j++) begin : c
                logic o; always_ff @(posedge ctrl_clk) o <= other_i; assign m[j] = o & zero;
            end
            wire tap = sel | (|m);
            for (genvar i = 0; i < 600; i++) begin : r
                logic a, b;
                always_ff @(posedge dst_clk) begin b <= a; if (tap) a <= src; else a <= 0; end
                assign q[i] = b;
            end
        endmodule"""
        rows = [r for r in analyze(BIN, rtl, ()) if r["source"] == "top.src"]
        self.assertEqual(len(rows), 600)
        self.assertEqual({(r["sync_type"], "capture_selector" in r) for r in rows}, {("two_ff", False)})

    def test_guard_domain_does_not_accept_a_modified_or_ambiguous_wire(self):
        for site in ("mux", "task_if"):
            rtl = guard_domains.Sample(site, "dst_pos", True).rtl
            for expr in ("tap & sel_i", "tap; assign enable = sel_i", "sel_i"):
                with self.subTest(site=site, expr=expr):
                    body = rtl.replace("assign enable = tap;", f"assign enable = {expr};")
                    rows, _ = analyze(BIN, body, ("--network-json",), graph=True)
                    data, = (row for row in rows if row["source"] == "top.src")
                    self.assertEqual((data["category"], data["sync_type"]), ("VIOLATION", "none"))

    def test_guard_domain_requires_matching_sgdc_period_and_waveform(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp, "guard.sgdc")
            for ctrl, mismatch in (("B -period 10 -edge {0 5}", None), ("B -period 10 -edge {1 6}", "waveform"),
                                   ("B -period 11 -edge {0 5}", "period"), ("C -period 10 -edge {0 5}", "domain")):
                path.write_text("current_design top\nclock -name src_clk -domain A -period 11\n"
                                "clock -name dst_clk -domain B -period 10 -edge {0 5}\n"
                                f"clock -name ctrl_clk -domain {ctrl}\n")
                plain = (guard_domains.Sample(site, "ctrl_pos", wire)
                         for site, wire in product(guard_domains.SITES, (False, True)))
                inverted = (guard_logic.Sample(site, "remote_inv", wire)
                            for site, wire in product(("inline_if", "inline_case"), (False, True)))
                for case in chain(plain, inverted):
                    with self.subTest(name=case.name, ctrl=ctrl):
                        rows, _ = analyze(BIN, case.rtl, ("--sgdc", str(path), "--network-json"), graph=True)
                        data, = (row for row in rows if row["source"] == "top.src")
                        expected = ("VIOLATION", "none") if mismatch else ("INFO", "two_ff")
                        self.assertEqual((data["category"], data["sync_type"]), expected)
                        self.assertEqual(data.get("capture_selector", {}).get("reason"), mismatch)

    def test_a_local_mux_does_not_clear_an_unverified_capture_control(self):
        for site in ("mux", "mux_case", "task_if", "task_local", "task_case"):
            rtl = guarded.Sample(site).rtl
            for reason, text in (
                ("primary", rtl.replace("always_ff @(posedge dst_clk) sel <= sel_i;", "assign sel = sel_i;")),
                ("other_edge", rtl.replace("posedge dst_clk) sel", "negedge dst_clk) sel")),
                ("outer", rtl.replace("stage2 <= stage1;", "stage2 <= stage1; if (src_i)")),
            ):
                with self.subTest(site=site, reason=reason):
                    rows, _ = analyze(BIN, text, ("--network-json",), graph=True)
                    row, = (r for r in rows if r["source"] == "top.src")
                    self.assertEqual((row["category"], row["sync_type"]), ("VIOLATION", "none"))

    def test_task_module_write_and_copyout_have_separate_visible_fanout(self):
        rtl = (Path(__file__).parent / "cdc/basic/task_branch_outputs.sv").read_text()
        rtl = rtl.replace("module task_branch_outputs", "module top")
        rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
        targets = {"top.m_w", "top.q_modw"}
        self.assertCountEqual([(r["dest"], r["category"]) for r in rows if r["source"] == "top.a10"],
                              [(dst, "VIOLATION") for dst in targets])
        self.assertEqual({dst for src, dst in observe(net) if src == "top.a10"}, targets)

    def test_task_module_writes_take_effect_before_output_copyback(self):
        for case in mixed.cases():
            self.check_routes(case, {("top." + src, "top." + dst): role for dst, pins in case.pin_roles.items()
                                     for src, role in pins.items() if role != "absent"})

    def test_task_copyout_keeps_caller_reads_distinct_from_previous_output_writes(self):
        self.check_word_sites("output", "output_seed", "inout")
        for case in copyout.cases():
            expected = {("top." + src, "top." + dst): role for dst, pins in case.pin_roles.items()
                        for src, role in pins.items() if role != "absent"}
            self.check_routes(case, expected)

    def test_task_blocks_read_their_own_earlier_writes(self):
        self.check_word_sites("double", "double_copy")

    def test_task_blocks_keep_the_original_guard_and_leave_other_lanes_alone(self):
        case = words.Sample("shared")
        for branch, q, snap in [
                ("if (a[1]) begin a[1] = x; b[0] = a[1]; end else b[0] = y;",
                 {"p": "both", "t": "data"}, {"p": "control", "t": "data", "u": "data"}),
                ("if (c) begin a[1] = y; a[1] = x; b[1] = x; end else b[0] = y;",
                 {"p": "control", "t": "data"}, {"p": "control", "u": "data"}),
                ("if (c) begin a[1] = x; b[0] = y; end",
                 {"p": "control", "t": "data"}, {"p": "control", "u": "data"}),
                ("if (c) begin a[1] = x; b[0] = a[1]; end else begin a[1] = y; b[0] = x; end",
                 {"p": "control", "t": "data", "u": "data"}, {"t": "data"})]:
            with self.subTest(branch=branch):
                rtl = case.rtl.replace("if (c) a[1] = x; else b[0] = y;", branch)
                if "if (a[1])" in branch:
                    rtl = rtl.replace("update(p, t, u);", "a[1] = p; update(p, t, u);")
                expected = {("top." + s, "top." + d): role for d, pins in (("q", q), ("snapshot", snap))
                            for s, role in pins.items()}
                self.check_routes(SimpleNamespace(name=branch, rtl=rtl), expected)

    def test_task_blocks_keep_the_statement_limit(self):
        case = words.Sample("double_copy")
        rtl = case.rtl.replace("a[1] = x;", "a[1] = ~a[1]; " * 130 + "a[1] = x;")
        rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
        row, = rows
        self.assertEqual((row["rule"], row["task_limit"]), ("Setup_task", {"kind": "statements", "limit": 128}))
        self.assertFalse(net.edges)
        expected = {("top." + s, "top." + d): role for d, pins in case.pin_roles.items() for s, role in pins.items()}
        self.check_routes(SimpleNamespace(name=case.name, rtl=rtl), expected, extra=("--deep-tasks",))

    def test_control_flow_preserves_roles_and_drops_the_unused_argument(self):
        for case in flow():
            expected = {("top." + src, "top.q"): role for src, role in case.roles.items() if role != "absent"}
            self.check_routes(case, expected, case.local)

    def test_two_state_case_drops_dead_input_and_has_a_zero_initial_result(self):
        for case in two_state_cases():
            self.check_routes(case, {("top.p", "top.q"): "data", ("top.t", "top.q"): "control"}, case.local)

    def test_four_state_case_can_preserve_a_prior_value_on_an_unknown_selector(self):
        case = next(two_state_cases())
        rtl = case.rtl.replace("bit k;", "logic k;")
        _, net = analyze(BIN, rtl, ("--network-json",), graph=True)
        self.assertEqual(observe(net)["top.u", "top.q"][0]["role"], "data")

    def test_final_return_only_follows_a_branch_that_exits(self):
        base = next(c for c in flow() if c.name == "early_inner_src")
        body = "if (l) return r; return ~r;"
        for early, actions in (
            (True, "if (l) begin : take return r; end return ~r;"),
            (False, "choose = ~r; if (l) choose = z; return r;"),
        ):
            with self.subTest(early=early):
                rtl = base.rtl.replace(body, actions)
                rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
                expected = {("top.p", "top.q"): "data"}
                if early:
                    expected["top.t", "top.q"] = "control"
                self.assertCountEqual([(r["source"], r["dest"]) for r in rows], expected)
                self.assertEqual({key: one[0]["role"] for key, one in observe(net).items()}, expected)

    def test_binary_case_can_start_with_either_label(self):
        base = next(c for c in flow() if c.name == "binary_inner_src")
        for arms in ("1'b0: choose = ~r; 1'b1: choose = r;",
                     "1'b1: begin choose = r; end 1'b0: begin choose = ~r; end"):
            rtl = base.rtl.replace("1'b1: choose = r; 1'b0: choose = ~r;", arms)
            rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
            self.assertCountEqual([row["source"] for row in rows], ["top.p", "top.t"])
            self.assertEqual({key: one[0]["role"] for key, one in observe(net).items()},
                             {("top.p", "top.q"): "data", ("top.t", "top.q"): "control"})

    def test_incomplete_function_update_does_not_invent_a_previous_result(self):
        sample = next(c for c in flow() if c.name == "default_inner_src")
        for statement in ("if (l) choose = r;", "case (l) 1'b1: choose = r; endcase"):
            with self.subTest(statement=statement):
                rtl = sample.rtl.replace("choose = ~r; if (l) choose = r;", statement)
                rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
                self.assertFalse(net.edges)
                row, = rows
                self.assertEqual((row["rule"], row["source"]), ("Setup_task", "top.receive"))
                self.assertEqual(row["task_limit"]["kind"], "local_value")

    def test_counted_function_loops_only_keep_the_live_assignments(self):
        for case in chain(loop_cases(), counted_cases()):
            self.check_routes(case, {("top.p", "top.q"): "data", ("top.t", "top.q"): "control"}, case.local)

    def test_unsupported_or_over_budget_function_loops_do_not_keep_a_prefix(self):
        for body, kind in (
            ("for (int i = 0; i < 2; i++) if (l) choose = r;", "write_value"),
            ("for (int i = 0; i < 2; i++) begin choose = r; i = i + 1; end", "write_value"),
            ("for (int i = 0; i < 2; i++) choose = i++ ? r : z;", "write_value"),
            ("for (int i = 0; i < 2; i += 0) choose = r;", "statements"),
            ("for (bit i = 0; i < 2; i++) choose = i ? r : z;", "statements"),
            ("for (int i = 0; i < 124; i++) choose = i ? r : z;", "statements"),
            ("for (int i = 0; i < 2; i++) i = 1;", "write_value"),
            ("for (int i = 0; i < 2; i += l) choose = r;", "write_value"),
            ("for (int i = 0; i < (l ? 2 : 1); i++) choose = i ? r : z;", "write_value"),
            ("for (integer i = 'x; i < 2; i++) choose = r;", "write_value"),
        ):
            rtl = next(loop_cases(body)).rtl
            for options in ((), ("--extended-checks",)):
                with self.subTest(body=body, options=options):
                    rows, net = analyze(BIN, rtl, (*options, "--network-json"), graph=True)
                    self.assertFalse(net.edges)
                    self.assertEqual([row["rule"] for row in rows], ["Setup_task"])
                    expected = (
                        {"kind": kind, "limit": 128}
                        if kind == "statements"
                        else {"kind": kind, "signal": "top.q"}
                    )
                    self.assertEqual(rows[0]["task_limit"], expected)

    def test_loop_first_and_last_in_budget_iterations_can_select_different_inputs(self):
        # The containing task and declaration leave 123 of the default 128 statements.
        for count in (1, 123):
            case = next(loop_cases(f"for (int i = 0; i < {count}; i++) choose = i ? r : z;"))
            source = "top.u" if count == 1 else "top.p"
            self.check_routes(case, {(source, "top.q"): "data"})

    def test_deep_tasks_uses_the_same_statement_pool_for_function_loops(self):
        for count in (124, 507, 508):
            case = next(loop_cases(f"for (int i = 0; i < {count}; i++) choose = i ? r : z;"))
            with self.subTest(count=count):
                if count <= 507:
                    self.check_routes(case, {("top.p", "top.q"): "data"}, extra=("--deep-tasks",))
                else:
                    rows, net = analyze(BIN, case.rtl, ("--deep-tasks", "--network-json"), graph=True)
                    self.assertFalse(net.edges)
                    notice, = rows
                    self.assertEqual(notice["task_limit"], {"kind": "statements", "limit": 512})

    def test_loop_counter_type_and_compound_step_determine_the_last_value(self):
        for body, source in (
            ("for (logic signed [0:2] k=-2; k<=1; ++k) choose = (k==1) ? r : z;", "p"),
            ("for (logic [0:2] k=0; k<=4; ++k) choose = k[0] ? r : z;", "p"),
            ("for (logic [2:0] k=0; k<=4; ++k) choose = k[0] ? r : z;", "u"),
            ("for (int k=0; k<=5; k+=(k==0) ? 2 : 3) choose = (k==5) ? r : z;", "p"),
            ("logic v; v = z; for (int i=0; i<0; ++i) v = r; choose = v;", "u"),
        ):
            with self.subTest(body=body):
                self.check_routes(next(loop_cases(body)), {("top." + source, "top.q"): "data"})

    def test_unresolved_loop_does_not_return_as_an_opaque_argument_or_vanish_in_a_local(self):
        self.check_unresolved_loop(next(dynamic_loop_cases()))
        for body in (
            "int n = l ? 1 : 2; for (int i=0; i<n; ++i) choose = i ? r : z;",
            "for (int i=0, j=0; i<2; i++) choose = i ? r : z;",
            "if (l) for (int i=0; i<2; ++i) choose = i ? r : z; else choose = z;",
            "for (integer i=0; i<1 ? 1 : 1'bz; ++i) choose = r;",
            "for (int k=0; k<2; k += (t ? 2 : 1)) choose = k ? r : z;",
        ):
            with self.subTest(body=body):
                self.check_unresolved_loop(next(loop_cases(body)))

    def check_unresolved_loop(self, sample):
        for target, declaration, use, call in (
            ("top.receive.a", "a", "q <= a;", "choose(p, t, u)"),
            ("top.receive.v", "r, l, z", "logic v; v = choose(r, l, z); q <= v;", "p, t, u"),
        ):
            rtl = sample.rtl.replace("receive(input logic r, l, z)", f"receive(input logic {declaration})")
            rtl = rtl.replace("q <= choose(r, l, z);", use).replace("receive(p, t, u)", f"receive({call})")
            for options in ((), ("--extended-checks",)):
                with self.subTest(target=target, options=options):
                    rows, net = analyze(BIN, rtl, (*options, "--network-json"), graph=True)
                    self.assertFalse(net.edges)
                    self.assertEqual([r["rule"] for r in rows], ["Setup_task"])
                    self.assertEqual(rows[0]["task_limit"], {"kind": "write_value", "signal": target})
                    context = rows[0]["task_context"]
                    self.assertEqual(context["target_kind"], "argument" if declaration == "a" else "local")
                    self.assertEqual(Path(context["file"]).name, "top.sv")
                    self.assertTrue(context["column"] > 0)

    def test_unresolved_indexed_write_points_to_the_address_in_all_call_positions(self):
        targets = {
            "inside": ("top.receive.value", "argument"), "after": ("top.receive.value", "argument"),
            "inner": ("top.q", "register"), "temporary": ("top.receive.tmp", "local"),
        }
        for site, (target, kind) in targets.items():
            rtl = dynamic_index.nested_write(site)
            for args in ((), ("--deep-tasks", "--extended-checks")):
                with self.subTest(site=site, args=args):
                    rows, net = analyze(BIN, rtl, (*args, "--network-json"), graph=True)
                    notices = [r for r in rows if r["rule"] == "Setup_task"]
                    self.assertEqual(len(notices), 1)
                    notice = notices[0]
                    self.assertEqual(notice["task_limit"], {"kind": "write_value", "signal": target})
                    self.assertIn("indexed write", notice["rationale"])
                    self.assertIn("address", notice["recommendation"])
                    self.assertNotIn("loop", notice["recommendation"])
                    context = notice["task_context"]
                    self.assertEqual((context["cause"], context["target_kind"]), ("indexed_write", kind))
                    line = rtl.splitlines()[context["line"] - 1]
                    self.assertTrue(line[context["column"] - 1:].startswith("idx] = mark(lo)"))
                    self.assertIn("choose(", rtl.splitlines()[notice["dest_line"] - 1])
                    self.assertFalse([pair for pair in observe(net) if pair[1] == "top.q"])
                    self.assertEqual(("top.u", "top.snapshot") in observe(net), site != "inside")

    def test_indexed_write_notice_skips_an_earlier_resolved_address(self):
        rtl = dynamic_index.nested_write("inside").replace("        if (sel)", """        saved[idx] = prior;
        if (sel)""")
        rows, _ = analyze(BIN, rtl, ("--network-json",), graph=True)
        notice, = [r for r in rows if r["rule"] == "Setup_task"]
        line = rtl.splitlines()[notice["task_context"]["line"] - 1]
        self.assertIn("mark(lo)", line)

    def test_indexed_write_limit_survives_argument_fallback_and_allows_deep_retry(self):
        for case in dynamic_index.wide_cases():
            with self.subTest(site=case.site):
                rows, net = analyze(BIN, case.rtl, ("--network-json",), graph=True)
                self.assertEqual([r["task_limit"] for r in rows if r["rule"] == "Setup_task"],
                                 [{"kind": "expressions", "limit": 16384}])
                self.assertFalse([pair for pair in observe(net) if pair[1] == "top.q"])
                rows, net = analyze(BIN, case.rtl, ("--deep-tasks", "--network-json"), graph=True)
                self.assertFalse([r for r in rows if r["rule"] == "Setup_task"])
                expected = {("top." + s, "top." + d): role for _, s, d, _, _, role, _ in case.labels
                            if role != "absent"}
                self.assertEqual({pair: paths[0]["role"] for pair, paths in observe(net).items()}, expected)

    def test_unresolved_task_write_names_the_receiver_and_rhs(self):
        for sample in dynamic_loop_cases():
            for options in ((), ("--extended-checks",)):
                with self.subTest(sample=sample.name, options=options):
                    rows, net = analyze(BIN, sample.rtl, options, graph=True)
                    self.assertFalse(net.edges)
                    notice, = rows
                    self.assertEqual((notice["rule"], notice["category"], notice["source"], notice["dest"]),
                                     ("Setup_task", "INFO", "top.receive", "top.q"))
                    self.assertEqual(notice["task_limit"], {"kind": "write_value", "signal": "top.q"})
                    self.assertIn("receive(p, t, u)", sample.rtl.splitlines()[notice["source_line"] - 1])
                    self.assertIn("choose(r, l, z)", sample.rtl.splitlines()[notice["dest_line"] - 1])
                    self.assertIn("top.q", notice["rationale"])
                    self.assertNotIn("limit of", notice["rationale"])
                    context = notice["task_context"]
                    self.assertEqual((context["target_kind"], context["cause"]), ("register", "loop_condition"))
                    text = sample.rtl.splitlines()[context["line"] - 1]
                    self.assertTrue(text[context["column"] - 1:].startswith("i < (l ? 3 : 2)"))
                    self.assertIn("loop condition", notice["rationale"])
                    self.assertNotIn("--deep-tasks", notice["recommendation"])

    def test_loop_stop_sites_distinguish_header_body_and_update(self):
        for loop, cause, token in (
            ("for (int k = l; k < 2; k++) choose = r;", "loop_initial", "l;"),
            ("for (int k = 0; k < 2; k += l) choose = r;", "loop_step", "k += l"),
            ("for (int k = 0; k < 2; k++) if (l) choose = r;", "loop_body", "if (l)"),
            ("int n = l; for (int k = 0; k < n; k++) choose = r;", "function_body", "choose("),
        ):
            with self.subTest(cause=cause):
                rtl = next(loop_cases(loop)).rtl
                rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
                self.assertFalse(net.edges)
                notice, = rows
                site = notice["task_context"]
                self.assertEqual(site["cause"], cause)
                line = rtl.splitlines()[site["line"] - 1]
                self.assertTrue(line[site["column"] - 1:].startswith(token), line)

    def test_unwrapping_one_write_does_not_bypass_the_statement_limit(self):
        sample = next(c for c in flow() if c.name == "block_inner_src")
        body = "begin " * 130 + "choose = r;" + " end" * 130
        rtl = sample.rtl.replace("choose = r;", body)
        rows, net = analyze(BIN, rtl, ("--network-json",), graph=True)
        row, = rows
        self.assertEqual((row["rule"], row["source"]), ("Setup_task", "top.receive"))
        self.assertEqual(row["task_limit"], {"kind": "statements", "limit": 128})
        self.assertFalse(net.edges)

    def test_function_branches_preserve_both_result_inputs_and_other_arguments(self):
        self.check_branch_cases("function_branches")

    def test_simplified_controls_explain_what_the_binary_model_removed(self):
        for name, rtl in arrival_cases():
            if name not in ("binary_identity", "xor_lane") and not name.startswith("repeated_not"):
                continue
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = analyze(BIN, rtl, (*args, "--network-json"), graph=True)
                    pair = ("top.t", "top.q")
                    row, = [r for r in rows if (r["source"], r["dest"]) == pair]
                    self.assertEqual(observe(net)[pair][0]["role"], "control")
                    self.assertEqual((row["category"], row["sync_type"]), ("INFO", "none"))
                    check = row["hold_check"]
                    self.assertEqual((check["status"], check["reason"]), ("proven", "No bit of t reaches q."))
                    self.assertEqual(check.get("path_exclusion"), "control_simplified")
                    self.assertIn("control", row["rationale"])
                    self.assertIn("binary model", row["rationale"])
                    self.assertNotIn("array", row["rationale"])
                    self.assertIn("synthesis", row["recommendation"])
                    self.assertNotIn("There is no crossing", row["recommendation"])
                    for other in rows:
                        if other is not row:
                            self.assertNotIn("path_exclusion", other.get("hold_check", {}))

    def test_reconvergent_arrivals_keep_the_warning_when_only_the_settled_value_is_known(self):
        # Two positive binary pulse controls and three unknown/overlap controls.
        controls = {"gap", "overlap", "complementary_if", "binary_case", "binary_casez"}
        examples = dict(arrival_cases())
        for name in sorted(controls):
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = analyze(BIN, examples[name], (*args, "--network-json"), graph=True)
                    pair = ("top.t", "top.q")
                    row, = [r for r in rows if (r["source"], r["dest"]) == pair]
                    self.assertEqual((row["rule"], row["category"]), ("Ac_cdc01", "VIOLATION"))
                    check = row["hold_check"]
                    self.assertEqual(check["status"], "unproven")
                    self.assertTrue(check["settled_data_independent"])
                    self.assertNotIn("path_exclusion", check)
                    self.assertIn("glitch", row["recommendation"])
                    role = "data" if name in ("gap", "overlap") else "control"
                    self.assertEqual(observe(net)[pair][0]["role"], role)

    def test_arrival_probe_separates_a_pulse_trigger_from_its_enabling_inputs(self):
        for mode, pins in (("closed_high", ("a1", "a0", "d", "p")), ("closed_low", ("a1", "a0", "d", "p")),
                           ("guard", ("a1", "a0", "d", "p")), ("then_only", ("a1",)), ("else_only", ("a0",))):
            case = correlated.Sample("inline", mode)
            rows, _ = analyze(BIN, case.rtl, ("--network-json",), graph=True)
            target = {r["source"].split(".")[-1]: r for r in rows if r["dest"] == "top.snapshot"}
            for pin in pins:
                with self.subTest(mode=mode, pin=pin):
                    row = target[pin]
                    h = row["hold_check"]
                    self.assertEqual((row["category"], h["status"], h["trace"]), ("VIOLATION", "unproven", []))
                    self.assertTrue(h["settled_data_independent"])
                    self.assertNotIn("vcd", h)
                    a = h["arrival_probe"]
                    self.assertEqual((a["trigger"], a["source_bit"], a["dest_bit"]),
                                     ("top.p", row["source"], row["dest"]))
                    self.assertEqual(a["role"], "trigger" if pin == "p" else "condition")
                    self.assertIn("top.p", row["recommendation"])
                    self.assertIn("arrival", row["recommendation"])
                    self.assertIn("fixed input" if pin != "p" else "fanout", row["recommendation"])
                    order = a["order"]
                    self.assertEqual(sorted(order), list(range(1, 5 if mode == "guard" else 3)))
                    for i in order:
                        self.assertEqual(a["expression"].count(f"@{i}"), 1)
                    d = a["d"]
                    self.assertEqual(len(d), len(order) + 1)
                    self.assertEqual(d[0], d[-1])
                    self.assertEqual(set(d), {"0", "1"})
                    fixed = {p["signal"]: p["value"] for p in a["fixed_inputs"]}
                    self.assertNotIn("top.p", fixed)
                    self.assertNotEqual(fixed["top.d"], fixed["top.u"])
                    if pin == "p":
                        self.assertNotIn("flipped_d", a)
                    else:
                        self.assertIn(row["source"], fixed)
                        self.assertEqual(a["flipped_d"], d[0] * len(d))
            for pin in target.keys() - set(pins):
                self.assertNotIn("arrival_probe", target[pin].get("hold_check", {}))

    def test_arrival_probe_obeys_quasi_static_and_mode_constraints(self):
        case = correlated.Sample("inline", "closed_high")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "mode.sgdc"
            for extra, expected in (("quasi_static -name p", None), ("set_case_analysis -name p -value 1", None),
                                    ("set_case_analysis -name a0 -value 0", None),
                                    ("set_case_analysis -name u -value 0", "010"),
                                    ("set_case_analysis -name u -value 1", "101")):
                with self.subTest(mode=extra):
                    path.write_text("current_design top\nclock -name src_clk -domain A -period 10\n"
                                    f"clock -name dst_clk -domain B -period 11\n{extra}\n")
                    rows, _ = analyze(BIN, case.rtl, ("--network-json", "--sgdc", str(path)), graph=True)
                    check, = [r["hold_check"] for r in rows if r["source"] == "top.d" and r["dest"] == "top.snapshot"]
                    self.assertEqual(check.get("arrival_probe", {}).get("d"), expected)

    def test_arrival_probe_requires_an_explicit_binary_pulse_and_complete_operands(self):
        for name, rtl in arrival_cases():
            if name not in ("gap", "overlap", "complementary_if"):
                continue
            with self.subTest(name=name):
                rows, _ = analyze(BIN, rtl, ("--network-json",), graph=True)
                check, = [r["hold_check"] for r in rows if r["source"] == "top.t"]
                self.assertEqual(check["status"], "unproven")
                if name == "complementary_if":
                    self.assertNotIn("arrival_probe", check)
                    continue
                a = check["arrival_probe"]
                self.assertEqual((a["role"], a["trigger"], a["dest_bit"]), ("trigger", "top.t", "top.q"))
                self.assertEqual(a["d"], "101" if name == "gap" else "010")
                self.assertEqual(a["fixed_inputs"], [{"signal": "top.p", "value": int(name == "gap")}])

    def test_complementary_branches_cover_both_binary_values_without_hiding_gaps(self):
        self.check_branch_cases("complementary_branches")
        for case in branches.controls():
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=case.name, args=args):
                    rows, net = analyze(BIN, case.rtl, (*args, "--network-json"), graph=True)
                    self.assertFalse(net.edges)
                    row, = rows
                    self.assertEqual((row["rule"], row["source"]), ("Setup_task", "top." + case.task))
                    self.assertEqual(row["task_limit"], {"kind": "local_value", "signal": case.signal})

    def test_ordered_effects_keep_the_input_snapshot_and_update_the_caller(self):
        for case in chain(effects.cases(), effects.controls(), actual_controls()):
            expected = {("top." + src, "top." + dst) for dst, inputs in case.pin_roles.items()
                        for src, role in inputs.items() if role != "absent"}
            for options in ((), ("--extended-checks",)):
                with self.subTest(name=case.name, options=options):
                    rows, net = analyze(BIN, case.rtl, options, graph=True)
                    targets = {"top.q", "top.snapshot"}
                    self.assertCountEqual([(r["source"], r["dest"], r["rule"], r["category"]) for r in rows
                                           if r["dest"] in targets],
                                          [(*key, "Ac_cdc01", "VIOLATION") for key in expected])
                    found = {k: v for k, v in observe(net).items() if k[1] in targets}
                    self.assertEqual(set(found), expected)
                    for pair, paths in found.items():
                        route, = paths
                        self.assertEqual(route["role"], "data", pair)
                        self.assertTrue(route["path"], pair)

    def check_branch_effects(self, sites=None, samples=branch_effects.cases, rewrite=None):
        for case in samples():
            if sites is not None and case.site not in sites:
                continue
            expected = {("top." + s, "top." + d): role for _, s, d, _, _, role, _ in case.labels
                        if role != "absent"}
            alerts = {("top." + s, "top." + d) for _, s, d, _, _, _, rule in case.labels if rule == "raw"}
            if rewrite:
                case = SimpleNamespace(name=case.name, rtl=rewrite(case))
            self.check_routes(case, expected, alert_pairs=alerts)

    def test_function_branch_updates_the_caller_after_input_evaluation(self):
        self.check_branch_effects(("before", "inside", "after"))

    def test_conditional_shared_writes_retain_the_prior_value_only_on_uncovered_paths(self):
        case = branch_effects.Sample("direct", "after", "src")
        both = "if (sel) saved = data_in; else saved = ~data_in;"
        for body, prior in (
            ("if (sel) saved = data_in;", True),
            ("case (sel) 1'b1: saved = data_in; endcase", True),
            ("case (sel) 1'b1: saved = data_in; default: saved = ~data_in; endcase", False),
        ):
            expected = {("top.u", "top.q"): "data", ("top.p", "top.snapshot"): "data",
                        ("top.t", "top.snapshot"): "control"}
            if prior:
                expected["top.u", "top.snapshot"] = "data"
            self.check_routes(SimpleNamespace(name=body, rtl=case.rtl.replace(both, body)), expected)

    def test_incomplete_shared_branch_preserves_state_when_the_caller_supplies_no_default(self):
        case = branch_effects.Sample("direct", "after", "src")
        rtl = case.rtl.replace("saved = u;", "").replace(" else saved = ~data_in;", "")
        for options in ((), ("--extended-checks",)):
            _, net = analyze(BIN, rtl, (*options, "--network-json"), graph=True)
            graph = observe(net)
            self.assertIn(("top.saved", "top.snapshot"), graph)
            self.assertEqual(graph["top.saved", "top.snapshot"][0]["role"], "data")
            self.assertEqual(graph["top.p", "top.saved"][0]["role"], "data")
            self.assertEqual(graph["top.t", "top.saved"][0]["role"], "control")

    def test_shared_updates_reach_the_selector_before_the_store(self):
        self.check_branch_effects(shared_updates.SITES, shared_updates.cases)

    def test_task_alternative_slices_can_each_address_the_observed_bit(self):
        base = shared_updates.SharedUpdate("task", "rise").rtl.replace("{1'b0, a0}", "2'b00")
        expected = {("top.u", "top." + name): "data" for name in ("q", "snapshot")}
        expected.update({("top.d", "top.snapshot"): "data", ("top.p", "top.snapshot"): "control"})
        for branch in ("if (c) sel[1] = 1'b1; else sel[0] = 1'b1;",
                       "case (c) 1'b1: sel[1] = 1'b1; default: sel[0] = 1'b1; endcase"):
            rtl = base.replace("if (c) sel[1] = 1'b1;", branch)
            for lane in (1, 2):
                source = rtl.replace("snapshot <= saved[3]", f"snapshot <= saved[{lane}]")
                self.check_routes(SimpleNamespace(name=(branch, lane), rtl=source), expected)

    def test_function_return_commits_after_writes_to_the_same_selector(self):
        base = shared_updates.SharedUpdate("function", "rise").rtl
        for target, result, controls in (
                ("sel[0]", "1'b1", ("p",)),
                ("sel[0]", "1'b0", ()),
                ("sel[1]", "t", ("t", "a0")),
                ("sel[0]", "t", ("p", "t"))):
            rtl = base.replace("unused[0] = update(p)", f"{target} = update(p)")
            rtl = rtl.replace("update = 1'b0", f"update = {result}")
            expected = {("top.u", "top." + dst): "data" for dst in ("q", "snapshot")}
            if controls:
                expected[("top.d", "top.snapshot")] = "data"
                expected.update({("top." + pin, "top.snapshot"): "control" for pin in controls})
            self.check_routes(SimpleNamespace(name=f"{target}={result}", rtl=rtl), expected)

    def test_constant_addresses_prune_only_lanes_fixed_at_store_time(self):
        self.check_branch_effects(samples=constant_index.cases)

    def test_nested_arguments_conflicting_with_a_conditional_write_stay_unordered(self):
        case = branch_effects.Sample("direct", "inside", "src")
        helper = "function automatic logic pick(input logic x, y); pick = x; endfunction"
        call = "choose(p, t, u)"
        for args in (call + ", saved", "saved, " + call, call + ", " + call):
            rtl = case.rtl.replace("task automatic", helper + "\n    task automatic")
            rtl = rtl.replace("receive(" + call + ")", "receive(pick(" + args + "))")
            for options in ((), ("--extended-checks",)):
                with self.subTest(args=args, options=options):
                    rows, net = analyze(BIN, rtl, (*options, "--network-json"), graph=True)
                    self.assertFalse([pair for pair in observe(net) if pair[1] in ("top.q", "top.snapshot")])
                    self.assertEqual([row["task_limit"] for row in rows if row["rule"] == "Setup_task"],
                                     [{"kind": "argument_order", "signal": "top.saved"}])

    def test_task_rhs_effects_reach_the_caller_with_and_without_a_temporary(self):
        self.check_branch_effects(("inner", "temporary"))

    def test_overwritten_function_result_still_updates_the_shared_signal(self):
        case = branch_effects.Sample("direct", "inner", "src")
        expected = {("top.p", "top.q"): "data", ("top.p", "top.snapshot"): "data",
                    ("top.t", "top.snapshot"): "control"}
        for statement in ("q <= choose(a, b, c); q <= a;",
                          "logic tmp; tmp = choose(a, b, c); tmp = a; q <= tmp;"):
            rtl = case.rtl.replace("q <= choose(a, b, c);", statement)
            self.check_routes(SimpleNamespace(name=statement, rtl=rtl), expected)

    def test_task_rhs_effects_do_not_change_an_earlier_nonblocking_sample(self):
        case = branch_effects.Sample("direct", "inner", "src")
        rtl = case.rtl.replace("        snapshot <= saved;\n", "")
        rtl = rtl.replace("q <= choose", "snapshot <= saved; q <= choose")
        expected = {("top.u", "top.q"): "data", ("top.u", "top.snapshot"): "data"}
        self.check_routes(SimpleNamespace(name=case.name, rtl=rtl), expected)

    def test_task_rhs_does_not_commit_guarded_or_unordered_effects(self):
        case = branch_effects.Sample("direct", "inner", "src")
        helper = "function automatic logic pick(input logic x, y); pick = x; endfunction"
        base = case.rtl.replace("task automatic", helper + "\n    task automatic")
        base = base.replace("        snapshot <= saved;\n", "").replace("endtask", "snapshot <= saved; endtask")
        for statement, kind, signal in (
            ("if (b) q <= choose(a, b, c);", "write_value", "top.q"),
            ("q <= b ? choose(a, b, c) : c;", "write_value", "top.q"),
            ("q <= pick(choose(a, b, c), saved);", "argument_order", "top.saved"),
            ("q <= pick(saved, choose(a, b, c));", "argument_order", "top.saved"),
        ):
            rtl = base.replace("q <= choose(a, b, c);", statement)
            for options in ((), ("--extended-checks",)):
                with self.subTest(statement=statement, options=options):
                    rows, net = analyze(BIN, rtl, (*options, "--network-json"), graph=True)
                    self.assertFalse([pair for pair in observe(net) if pair[1] in ("top.q", "top.snapshot")])
                    self.assertEqual([row["task_limit"] for row in rows if row["rule"] == "Setup_task"],
                                     [{"kind": kind, "signal": signal}])

    def test_packed_reassembly_tracks_every_source_and_role_after_a_partial_write(self):
        self.check_branch_effects(samples=overlay.cases)

    def test_conditional_function_write_replaces_only_its_selected_lane(self):
        self.check_branch_effects(branch_effects.SITES, branch_effects.lane_cases)

    def test_conditional_function_writes_to_different_bits_preserve_the_untouched_lane(self):
        self.check_branch_effects(branch_effects.SITES, split.cases)

    def test_unwritten_bits_remain_independent_of_the_choice(self):
        self.check_branch_effects(branch_effects.SITES, split.gaps)

    def test_overlapping_function_writes_preserve_each_selected_bit_and_control(self):
        self.check_branch_effects(branch_effects.SITES, overlap.cases)

    def test_indexed_store_observes_the_address_at_the_time_of_the_write(self):
        self.check_branch_effects(samples=local_index.cases)

    def test_one_label_and_default_preserve_the_overlap(self):
        def as_case(case):
            statement = case.update.replace("if (sel)", "case (sel) 1'b1:").replace("else", "default:") + " endcase"
            return case.rtl.replace(case.update, statement)

        self.check_branch_effects(branch_effects.SITES, overlap.cases, as_case)

    def test_shared_indexed_writes_reach_the_snapshot_and_leave_the_bypass_alone(self):
        self.check_branch_effects(branch_effects.SITES, dynamic_index.shared_cases)

    def test_indexed_function_locals_keep_the_live_payload_address_and_prior_value(self):
        self.check_branch_effects(dynamic_index.SITES, dynamic_index.cases)

    def test_reassembled_word_excludes_shadowed_addresses_and_unrelated_guards(self):
        self.check_branch_effects(samples=address_overlay.cases)

    def test_indexed_function_writes_honor_declared_bounds_and_address_signedness(self):
        self.check_branch_effects(dynamic_index.SITES, dynamic_index.range_cases)

    def test_signed_singleton_vectors_preserve_the_same_bit_as_unsigned_locals(self):
        def singletons():
            for case in dynamic_index.range_cases():
                if case.size == 1:
                    for store in ("mixed", "bare", "guard"):
                        yield replace(case, store=store)

        def signed_local(case):
            decl = f"logic [{case.low}:{case.low}] saved;"
            self.assertIn(decl, case.rtl)
            return case.rtl.replace(decl, f"logic signed [{case.low}:{case.low}] saved;")

        self.check_branch_effects(dynamic_index.SITES, singletons, signed_local)

    def test_shared_write_can_use_the_same_bit_as_payload_and_address(self):
        expected = {
            ("top.u", "top.q"): "data",
            ("top.p", "top.snapshot"): "both",
            ("top.t", "top.snapshot"): "control",
            ("top.u", "top.snapshot"): "data",
        }
        for site in dynamic_index.SITES:
            case = branch_effects.Sample("direct", site, "src", (1, 0, 1, 1))
            rtl = case.rtl.replace("else saved[1]", "else saved[data_in]")
            self.assertNotEqual(rtl, case.rtl)
            self.check_routes(SimpleNamespace(name=case.name, rtl=rtl), expected)

    def test_shared_indexed_store_without_a_default_preserves_state_and_rejects_ambiguous_calls(self):
        case = dynamic_index.Sample("inner", 2, 4, 3, 3, shared=True)
        rtl = case.rtl.replace("saved = {4{u}};", "")
        self.assertNotEqual(rtl, case.rtl)
        expected = {
            ("top." + src, "top." + dst): "data" if src in ("p", "d") else "control"
            for src in ("p", "d", "a0", "a1", "t") for dst in ("saved", "snapshot")
        }
        expected["top.u", "top.q"] = "data"
        prior = ("top.saved", "top.snapshot")
        self.check_routes(SimpleNamespace(name=case.name, rtl=rtl), {**expected, prior: "data"},
                          alert_pairs=expected)

        for blocked, cause in ((rtl.replace("q <= choose", "q <= a && choose"), "function_body"),
                               (rtl.replace("1:0] idx", "65:0] idx"), "indexed_write")):
            for args in ((), ("--extended-checks",)):
                with self.subTest(cause=cause, args=args):
                    rows, net = analyze(BIN, blocked, (*args, "--network-json"), graph=True)
                    self.assertFalse(observe(net))
                    row, = rows
                    self.assertEqual((row["rule"], row["task_context"]["cause"]), ("Setup_task", cause))

    def test_scratch_values_do_not_hide_state_seen_by_a_later_clock(self):
        for name, rtl, scratch, retained in temporary_cases():
            for args in ((), ("--extended-checks",)):
                with self.subTest(name=name, args=args):
                    rows, net = analyze(BIN, rtl, args, graph=True)
                    graph = observe(net)
                    for var in retained:
                        ref = "top." + var
                        self.assertIn(ref, net.names)
                        self.assertTrue(any(dest == ref for _, dest in graph))
                        target = "top.tap" if name.startswith("observer_") else "top.q"
                        self.assertIn((ref, target), graph)
                    transient = {"top." + s for s in scratch}
                    self.assertFalse(transient.intersection(net.names), net.names)
                    self.assertFalse([r["id"] for r in rows if {r["source"], r["dest"]} & transient])

    def test_local_value_gaps_identify_the_call_and_the_first_missing_input(self):
        for rtl, token in (
            (undriven().rtl, "v[1]"),
            (Task("logic [2:0] v; logic [2:0] w; v[2] = r; v[0] = l; w = v; q <= w[1];").render(), "v; q"),
            (Task("logic v; if (l) v = r; q <= v;").render(), "v = r"),
            (Task("logic v; if (l) v = r; if (!r) v = l; q <= v;").render(), "v = r"),
            (Task("logic v, w; if (l) v = r; if (!l) w = r; q <= v;").render(), "v = r"),
            (Task("logic v; if (l) v = r; if (!l) v = ~v; q <= v;").render(), "v; q"),
            (Task("logic v; if (l) v = v; if (!l) v = r; q <= v;").render(), "v; if"),
        ):
            for options in ((), ("--extended-checks",)):
                with self.subTest(token=token, options=options):
                    rows, net = analyze(BIN, rtl, options, graph=True)
                    self.assertFalse(net.edges)
                    row, = rows
                    self.assertEqual((row["rule"], row["category"]), ("Setup_task", "INFO"))
                    self.assertEqual(row["task_limit"], {"kind": "local_value", "signal": "top.receive.v"})
                    self.assertEqual((row["source"], row["dest"]), ("top.receive", "top.receive.v"))
                    self.assertIn("receive(p, t)", rtl.splitlines()[row["source_line"] - 1])
                    line = rtl.splitlines()[row["dest_line"] - 1]
                    self.assertTrue(line[row["dest_column"] - 1:].startswith(token), line)
                    self.assertIn("top.receive.v", row["rationale"])
                    self.assertIn("crossings", row["rationale"])
                    self.assertIn("every", row["recommendation"])

    def test_conflicting_arguments_do_not_pick_a_schedule(self):
        for rtl in [order_probe(), *(item.rtl for item in effects.order_probes())]:
            for options in ((), ("--extended-checks",)):
                with self.subTest(rtl=rtl, options=options):
                    rows, net = analyze(BIN, rtl, options, graph=True)
                    self.assertFalse([r for r in rows if r["dest"] in ("top.q", "top.snapshot")])
                    self.assertFalse([pair for pair in observe(net) if pair[1] in ("top.q", "top.snapshot")])

                    notice, = [r for r in rows if r["rule"] == "Setup_task"]
                    self.assertEqual((notice["source"], notice["category"]), ("top.receive", "INFO"))
                    self.assertEqual(notice["task_limit"], {"kind": "argument_order", "signal": "top.saved"})
                    self.assertIn("top.saved", notice["rationale"])
                    self.assertIn("order", notice["rationale"])
                    self.assertIn("separate", notice["recommendation"])
                    self.assertIn("receive(", rtl.splitlines()[notice["source_line"] - 1])
                    self.assertEqual(notice["dest"], "top.saved")
                    line = rtl.splitlines()[notice["dest_line"] - 1]
                    self.assertIn("function automatic", line)
                    self.assertTrue(line[notice["dest_column"] - 1:].startswith("saved = a;"))

    def test_crossings_and_graph_keep_the_sampled_source(self):
        for case in chain(cases(), cases(boundaries=True), priority(), bindings("formals"), bindings("guards"),
                          bindings("packing"), bindings("casts"), bindings("functions"), boundary("aliases"), actuals(),
                          predecessors.cases(), predecessors.controls(), bindings("locals"), boundary("case_keys"),
                          references.cases(), references.controls(), references.scope_controls(),
                          (c for c in boundary("selectors") if c.name != "complementary_if"),
                          boundary("slices"), (c for c in boundary("lanes") if c.name != "xor_lane")):
            if case.limit:
                continue
            rule, category = ("Ac_cdc01", "VIOLATION")
            if case.second:
                rule, category = ("Ac_cdc02", "CAUTION") if case.logic else ("Ac_cdc01", "INFO")
            roles = getattr(case, "pin_roles", case.roles)
            pairs = [("top." + src, "top." + dst) for dst, reads in roles.items()
                     for src, role in reads.items() if role != "absent"]
            for options in ((), ("--extended-checks",)):
                with self.subTest(case=case.name, options=options):
                    rows, net = analyze(BIN, case.rtl, options, graph=True)
                    constant = [r for r in rows if r["rule"] == "Clock_data_constant"]
                    self.assertEqual(bool(constant), bool(options) and not pairs)
                    self.assertCountEqual(
                        [(r["source"], r["dest"], r["rule"], r["category"], r["sync_type"]) for r in rows
                         if r not in constant],
                        [(*pair, rule, category, "two_ff" if case.second else "none") for pair in pairs],
                    )
                    graph = observe(net)
                    expected = pairs + ([("top.q", "top.qq")] if case.second else [])
                    self.assertCountEqual(list(graph), expected)
                    for (src, dst), routes in graph.items():
                        route, = routes
                        self.assertTrue(route["path"])
                        role = "data" if dst == "top.qq" else roles[dst[4:]][src[4:]]
                        self.assertEqual(route["role"], role, (src, dst))
                        kinds = {"data": ["aligned"], "control": ["control"], "both": ["aligned", "control"]}
                        self.assertCountEqual(route["lanes"], [
                            {"kind": k, "source": [0, 1], "dest": [0, 1]} for k in kinds[role]])

    def test_deep_tasks_recovers_the_independent_pressure_labels(self):
        pressure = (c for c in chain(cases(), cases(boundaries=True), priority()) if c.limit)
        for case in chain(pressure, (c for c in cases(deep=True) if not c.limit)):
            expected = {("top." + s, "top." + d): role for d, reads in case.roles.items()
                        for s, role in reads.items() if role != "absent"}
            self.check_routes(case, expected, extra=("--deep-tasks",))

    def test_deep_tasks_still_bounds_each_kind_of_work(self):
        for case in cases(deep=True):
            if not case.limit:
                continue
            with self.subTest(case=case.name):
                kind, maximum = case.limit
                rows, net = analyze(BIN, case.rtl, ("--deep-tasks", "--network-json"), graph=True)
                notice, = rows
                self.assertEqual((notice["rule"], notice["source"]), ("Setup_task", "top." + case.task))
                self.assertEqual(notice["task_limit"], {"kind": kind, "limit": maximum})
                self.assertNotIn("--deep-tasks", notice["recommendation"])
                self.assertFalse(net.edges)

    def test_unreduced_work_still_warns_without_returning_a_prefix(self):
        for case in chain(cases(), cases(boundaries=True), priority()):
            if not case.limit:
                continue
            kind, limit = case.limit
            for options in ((), ("--extended-checks",)):
                with self.subTest(case=case.name, options=options):
                    rows, net = analyze(BIN, case.rtl, options, graph=True)
                    row, = rows
                    self.assertEqual((row["rule"], row["category"], row["source"]),
                                     ("Setup_task", "INFO", "top." + case.task))
                    self.assertEqual(row["task_limit"], {"kind": kind, "limit": limit})
                    self.assertIn("--deep-tasks", row["recommendation"])
                    self.assertNotIn("task_context", row)
                    self.assertIn(case.task + "(p, t)", case.rtl.splitlines()[row["source_line"] - 1])
                    self.assertEqual(Path(row["dest_file"]).name, "top.sv")
                    self.assertGreater(row["dest_line"], 0)
                    self.assertGreater(row["dest_column"], 0)
                    self.assertLess(row["dest_line"], row["source_line"])
                    if kind == "forwarding":
                        self.assertIn("forwarding", row["rationale"])
                        self.assertIn("mix(b, a)", case.rtl.splitlines()[row["dest_line"] - 1])
                    self.assertFalse(net.edges)


if __name__ == "__main__":
    unittest.main()
