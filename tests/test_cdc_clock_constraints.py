"""Check constraints against the FFs and clocks actually used by the elaboration."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
TWO = """module top(input logic clk_a, aclk, d, output logic q);
 logic s;
 always_ff @(posedge clk_a) s <= d;
 always_ff @(posedge aclk) q <= s;
endmodule"""
DIV = (Path(__file__).parent / 'cdc/basic/generated_period_hint.sv').read_text().replace(
    'generated_period_hint', 'top')
SGDC = """current_design top
clock -name top.clk_a -domain D -period 10
clock -name aclk -domain D -period 10
"""
PORT_RTL = """module top(input logic clk_a, aclk, d, output logic q);
 logic t;
 always_ff @(posedge aclk) t <= d;
 assign q = t;
endmodule"""
PORT_CLOCKS = SGDC.replace('aclk -domain D', 'aclk -domain R')
PORT_IO = 'input -name d -clock clk_a; output -name q -clock clk_a'


class ClockConstraints(unittest.TestCase):
    def run_case(self, rtl, text, *, sgdc=False, combined=False, extended=True, invalid=False, extra=()):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'top.sv').write_text(rtl)
            Path(tmp, 'constraints').write_text(text)
            prefix = '--cdc-' if combined else '--'
            args = [BIN, 'all' if combined else 'cdc', '--top', 'top', 'top.sv', '-o', 'out',
                    prefix + 'format', 'json', prefix + ('sgdc' if sgdc else 'sdc'), 'constraints', *extra]
            if extended:
                args.append(prefix + 'extended-checks')
            proc = subprocess.run(args, text=True, capture_output=True, cwd=tmp, check=False)
            if invalid:
                self.assertEqual(proc.returncode, 255, proc.stderr)
                self.assertIn('sgdc', proc.stderr.lower())
                return {}
            self.assertIn(proc.returncode, range(255), proc.stderr)
            return json.loads(Path(tmp, 'out', 'cdc' if combined else '', 'cdc_report.json').read_text())

    @staticmethod
    def data(out):
        return [(r['relationship'], r['category']) for r in out['crossings'] if r['rule'] == 'Ac_cdc01']

    def test_name_cannot_bind_another_input(self):
        for name in ('aclk', 'SRC'):
            for extended in (False, True):
                with self.subTest(name=name, extended=extended):
                    result = self.run_case(TWO, f'create_clock -name {name} -period 10 [get_ports clk_a]',
                                           extended=extended)
                    self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def divider(self, source='[get_ports clk_fast]', target='u_div/clk_o', ratio='-divide_by 2'):
        return self.run_case(DIV, 'create_clock -name A -period 10 [get_ports clk_fast]\n'
                             f'create_generated_clock -name B -source {source} {ratio} [get_pins {target}]')

    def test_pin_spelling_and_transparent_master(self):
        for pin in ('u_div/clk_o', 'u_div.clk_o', 'top.u_div.clk_o', 'top/u_div/clk_o'):
            for source in ('[get_ports clk_fast]', '[get_pins u_div/clk_i]', '[get_clocks A]'):
                with self.subTest(pin=pin, source=source):
                    result = self.divider(source, pin)
                    self.assertEqual(self.data(result), [('divided', 'CAUTION')])
                    self.assertFalse([c for c in result['crossings'] if c['rule'].startswith('Setup_')])
                    b, = [c for c in result['structural']['clocks'] if c['source'] == 'B']
                    self.assertEqual((b['period_ns'], b['master'], b['flops']), (20, 'A', 1))

    def test_no_invented_master_or_period(self):
        for opts in ({'source': '[get_ports A]'}, {'source': '[get_clocks clk_fast]'},
                     {'ratio': '-divide_by 0'}, {'ratio': '-edges {1 3 5}'}):
            with self.subTest(opts=opts):
                result = self.divider(**opts)
                b, = [c for c in result['structural']['clocks'] if c['source'] == 'B']
                self.assertIsNone(b['period_ns'])
                self.assertTrue(any(c['rule'].startswith('Setup_') for c in result['crossings']))

    def test_declared_master_name_has_priority_over_an_inferred_port(self):
        rtl = DIV.replace('clk_fast, rst_n, d_i', 'clk_fast, clk_other, rst_n, d_i')
        result = self.run_case(rtl, """create_clock -name clk_other -period 10 [get_ports clk_fast]
create_generated_clock -name B -source [get_clocks clk_other] -divide_by 2 [get_pins u_div/clk_o]""")
        b, = [c for c in result['structural']['clocks'] if c['source'] == 'B']
        self.assertEqual(b['period_ns'], 20)

    def test_sgdc_reports_unknown_pins_and_commands(self):
        result = self.run_case(TWO, SGDC.replace('aclk', 'absent') + 'unknown -name rst_n', sgdc=True)
        setup = {c['rule']: c for c in result['crossings'] if c['rule'].startswith('Setup_')}
        for rule in ('Setup_port', 'Setup_constraint'):
            self.assertEqual(setup[rule]['source'], 'SGDC')
        self.assertIn("clock 'absent'", setup['Setup_port']['rationale'])
        self.assertNotIn('create_clock', setup['Setup_port']['rationale'])
        self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def test_sgdc_reset_synchronizer_rejects_incomplete_or_conflicting_models(self):
        model = 'reset_synchronizer -name top.u.out_n -reset rst_n -clock aclk -value 0'
        for text in (model.split(' -clock')[0], model[:-1] + 'x', model + ' -sync', model + ' -clock aclk',
                     model.replace('top.u.out_n', 'u.*'), model + '\n' + model.replace('top.u.', 'u/'),
                     model + '\n' + model.replace('aclk', 'clk_a'), model + '\n' + model[:-1] + '1'):
            with self.subTest(text=text):
                self.run_case(TWO, SGDC + text, sgdc=True, invalid=True)

    def test_direct_capture_keeps_the_reset_model_without_a_hold_record(self):
        rtl = TWO.replace('aclk, d', 'aclk, rst_n, warm_reset, d').replace(
            'posedge aclk) q <= s;', 'posedge aclk or negedge rst_n) if (!rst_n) q <= 0; else q <= s;')
        clocks = SGDC.replace('aclk -domain D', 'aclk -domain B')
        decls = 'reset -name warm_reset -value 1 -sync\nreset -name rst_n -value 0 -async\n'
        self.assertNotIn('sgdc_reset_declarations', self.run_case(rtl, clocks, sgdc=True))
        for combined in (False, True):
            doc = self.run_case(rtl, clocks + decls, sgdc=True, combined=combined, extended=False)
            row, = [r for r in doc['crossings'] if r['source'] == 'top.s' and r['dest'] == 'top.q']
            self.assertTrue(row['direct_capture'])
            self.assertNotIn('hold_check', row)
            self.assertEqual(doc['sgdc_reset_declarations'], {
                'top.rst_n': {'active': 0, 'synchronous': False},
                'top.warm_reset': {'active': 1, 'synchronous': True},
            })

    def test_sgdc_reset_binds_only_the_flops_it_resets(self):
        rtl = """module top(input logic clk_a, por_n, d, output logic q, r);
always_ff @(posedge clk_a or negedge por_n)
  if (!por_n) q<=0; else begin q<=d; r<=d; end
endmodule"""
        clocks = "current_design top\nclock -name top.clk_a -domain A -period 10 -edge {0 5}\n"
        self.assertEqual(self.run_case(rtl, clocks, sgdc=True)['reset_usage'], [])
        for combined in (False, True):
            for decl in ('-name top.por_n -value 0', '-value 0 -name "top/por_n"', '-name por_n -value 0'):
                result = self.run_case(rtl, clocks + 'reset ' + decl, sgdc=True, combined=combined)
                pin, = result['reset_usage']
                self.assertEqual((pin['signal'], pin['polarity'], pin['ff_count'], pin['asynchronous']),
                                 ('top.por_n', 'active_low', 1, True))
                self.assertFalse(any(c['rule'].startswith('Setup_') for c in result['crossings']))
        for name, value, warning in [('por_n', 1, 'polarity'), ('d', 0, 'no matching'), ('absent', 1, 'matches no')]:
            result = self.run_case(rtl, clocks + f'reset -name {name} -value {value}', sgdc=True)
            self.assertEqual(result['reset_usage'], [])
            self.assertTrue(any(c['rule'].startswith('Setup_') and warning in c['rationale']
                                for c in result['crossings']))

    def test_sgdc_reset_requires_an_asserted_constant_write(self):
        rtl = """module top(input logic phase, clear, d, output logic q);
always_ff @(posedge clear or posedge phase) if (clear) q<=1; else q<=d;
endmodule"""
        clocks = 'clock -name phase -period 10\nreset -name clear -value 1'
        result = self.run_case(rtl, clocks, sgdc=True)
        pin, = result['reset_usage']
        self.assertEqual((pin['polarity'], pin['dest_domains']), ('active_high', ['phase']))
        for case in (rtl.replace('if (clear)', 'if (clear && d)'), rtl.replace('q<=1', 'q<=d'),
                     rtl.replace('if (clear)', 'if (!clear)'), rtl.replace('posedge clear or ', '')):
            self.assertEqual(self.run_case(case, clocks, sgdc=True)['reset_usage'], [])

    def test_sgdc_reset_follows_only_the_selected_struct_bit(self):
        rtl = """typedef struct packed { logic [0:1] clear; } bundle;
module leaf(input logic c, pin, d, output logic q);
always_ff @(posedge c or negedge pin) if (!pin) q<=0; else q<=d;
endmodule
module top(input logic clk_a, d, sel, input bundle ctrl, output logic q, r, s);
leaf a(clk_a, ctrl.clear[0], d, q);
leaf b(clk_a, ctrl.clear[1], d, r);
leaf u(clk_a, ctrl.clear[sel], d, s);
endmodule"""
        for lane, expected in (("0", "a"), ("1", "b"), ("2", None)):
            out = self.run_case(rtl, f"clock -name clk_a\nreset -name ctrl.clear[{lane}] -value 0", sgdc=True)
            self.assertEqual([r['signal'] for r in out['reset_usage']], [f'top.{expected}.pin'] if expected else [])
            if expected:
                self.assertFalse(any('no matching asynchronous' in c['rationale'] for c in out['crossings']))

    def test_sgdc_reset_uses_hierarchical_paths_and_local_polarity(self):
        rtl = """module leaf(input logic clk_a, clear, d, output logic q);
always_ff @(posedge clk_a or posedge clear) if (clear) q<=0; else q<=d;
endmodule
module top(input logic clk_a, por_n, other, d, output logic q, r);
leaf a(clk_a, ~por_n, d, q);
leaf b(clk_a, other, d, r);
endmodule"""
        for name, value in (('top.por_n', 0), ('a/clear', 1)):
            out = self.run_case(rtl, f'clock -name clk_a\nreset -name {name} -value {value}', sgdc=True)
            pin, = out['reset_usage']
            self.assertEqual((pin['signal'], pin['polarity']), ('top.a.clear', 'active_high'))
        for driver in ('wire n=por_n & d;', 'wand n=por_n; assign n=d;', 'wire n=por_n; buf(n,d);'):
            unsafe = rtl.replace('leaf a(clk_a, ~por_n', driver + ' leaf a(clk_a, ~n')
            out = self.run_case(unsafe, 'clock -name clk_a\nreset -name top.por_n -value 0', sgdc=True)
            self.assertEqual(out['reset_usage'], [])
            self.assertTrue(any(c['rule'] == 'Setup_port' for c in out['crossings']))

    def test_sgdc_reset_declaration_cannot_hide_a_data_or_control_crossing(self):
        rtl = """module top(input logic clk_a, aclk, d, sel, output logic q);
logic a;
always_ff @(posedge clk_a) a<=d;
wire hold_n=a & sel;
always_ff @(posedge aclk or negedge hold_n) if (!hold_n) q<=0; else q<=VALUE;
endmodule"""
        clocks = 'clock -name clk_a -domain A\nclock -name aclk -domain B\n'
        for value in ('d', 'a ^ d'):
            for text in (clocks, clocks + 'reset -name hold_n -value 0'):
                out = self.run_case(rtl.replace('VALUE', value), text, sgdc=True, extended=False)
                self.assertIn(('top.a', 'top.q', 'VIOLATION'),
                              [(c['source'], c['dest'], c['category']) for c in out['crossings']])

    def test_sgdc_failed_reset_check_cannot_change_the_clock(self):
        rtl = """module top(input logic event_i, phase, d, output logic q);
logic a;
always_ff @(posedge phase) a<=d;
always_ff @(posedge event_i or posedge phase) if (event_i) q<=d; else q<=a;
endmodule"""
        clocks = 'clock -name phase -period 10\nreset -name event_i -value 1'
        result = self.run_case(rtl, clocks, sgdc=True, extended=False)
        self.assertEqual(result['reset_usage'], [])
        self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def test_sgdc_unmatched_reset_cannot_hide_shared_input_violations(self):
        rtl = """module top(input logic clk_a, aclk, d, output logic q, r);
always_ff @(posedge clk_a) q<=d;
always_ff @(posedge aclk) r<=d;
endmodule"""
        clocks = SGDC.replace('aclk -domain D', 'aclk -domain B')
        for decl in ('', 'reset -name top.d -value 0', 'reset -name d -value 1'):
            with self.subTest(decl=decl):
                out = self.run_case(rtl, clocks + decl, sgdc=True)
                self.assertEqual(out['reset_usage'], [])
                self.assertCountEqual([(c['source'], c['dest'], c['category']) for c in out['crossings']
                                       if c['rule'] == 'Port_unsync'],
                                      [('top.d', 'top.q', 'VIOLATION'), ('top.d', 'top.r', 'VIOLATION')])

    def test_sgdc_rejects_incomplete_and_conflicting_resets(self):
        for decl in ('-name pin', '-name pin -value 2', '-value 0 -name *', '-name clk_a -value 0',
                     '-name pin -value 0 -value 1', '-name pin -value 0\nreset -name top.pin -value 1'):
            self.run_case(TWO, SGDC + 'reset ' + decl, sgdc=True, invalid=True)

    def test_sgdc_quasi_static_downgrades_async_without_claiming_proof(self):
        rtl = """module regbank(input logic clk_a, d, output logic val_a, val_b);
always_ff @(posedge clk_a) begin val_a <= d; val_b <= ~d; end
endmodule
module top(input logic clk_a, aclk, d, output logic qa, qb);
  logic val_a, val_b;
  regbank u_reg(clk_a, d, val_a, val_b);
  always_ff @(posedge aclk) begin qa <= val_a; qb <= val_b; end
endmodule"""
        clocks = "current_design top\nclock -name clk_a -domain A -period 10\nclock -name aclk -domain B -period 13\n"
        base = self.run_case(rtl, clocks, sgdc=True, extended=False)
        self.assertEqual(self.data(base), [('asynchronous', 'VIOLATION'), ('asynchronous', 'VIOLATION')])

        for decl in (
            'quasi_static -name top.u_reg.val_a\nquasi_static -name u_reg/val_b\n',
            'quasi_static -name "u_reg/val_*"\n',
            'quasi_static -name {u_reg.val_a "top.u_reg.val_b"}\n',
            'quasi_static -name u_reg.val_a u_reg/val_b\n',
            'quasi_static -name *.u_reg.*\n',
        ):
            with self.subTest(decl=decl):
                out = self.run_case(rtl, clocks + decl, sgdc=True, extended=False)
                self.assertEqual(self.data(out), [('asynchronous', 'INFO'), ('asynchronous', 'INFO')])
                self.assertEqual(out['unused_declarations'], [])
                ac01 = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
                self.assertEqual(len(ac01), 2)
                for row in ac01:
                    self.assertEqual(row['declaration']['kind'], 'quasi-static')
                    self.assertTrue(row['declaration']['id'].startswith('SGDC-QUASI-STATIC-'))
                    self.assertIn('not on structural evidence', row['rationale'])
                    self.assertNotEqual((row.get('hold_check') or {}).get('status'), 'proven')

        # Unused quasi_static is reported in unused_declarations and warns with --sgdc.
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'top.sv').write_text(rtl)
            Path(tmp, 'constraints.sgdc').write_text(
                clocks + 'quasi_static -name u_reg.val_a\nquasi_static -name u_reg.absent_q\n')
            proc = subprocess.run(
                [BIN, 'cdc', '--top', 'top', 'top.sv', '-o', 'out', '--format', 'json', '--sgdc', 'constraints.sgdc'],
                text=True, capture_output=True, cwd=tmp, check=False)
            self.assertEqual(proc.returncode, 1, proc.stderr)
            self.assertIn("--sgdc 'constraints.sgdc':5: quasi_static 'top.u_reg.absent_q'", proc.stderr)
            doc = json.loads(Path(tmp, 'out/cdc_report.json').read_text())
            self.assertEqual([u['signal'] for u in doc['unused_declarations']], ['top.u_reg.absent_q'])

        # Invalid quasi_static syntax exits 255.
        for bad in ('quasi_static', 'quasi_static -name', 'quasi_static -name {}',
                    'quasi_static -name q[1:]', 'quasi_static -name q[2147483648:0]',
                    'quasi_static -name {q b} c', 'quasi_static -name [get_nets a]', 'quasi_static -name u_reg.val_a -value 0',
                    'quasi_static -name top.u_reg.val_a\nquasi_static -name u_reg/val_a'):
            with self.subTest(bad=bad):
                self.run_case(rtl, clocks + bad + '\n', sgdc=True, extended=False, invalid=True)

        # Coexistence with --declare YAML: YAML applies first, SGDC covers the rest.
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'top.sv').write_text(rtl)
            Path(tmp, 'constraints.sgdc').write_text(clocks + 'quasi_static -name u_reg.val_b\n')
            Path(tmp, 'decl.yaml').write_text(
                'declarations:\n'
                '  - id: DECL-A\n'
                '    kind: quasi-static\n'
                '    signal: "top.u_reg.val_a"\n'
                '    reason: "configured once at init"\n')
            proc = subprocess.run(
                [BIN, 'cdc', '--top', 'top', 'top.sv', '-o', 'out', '--format', 'json',
                 '--sgdc', 'constraints.sgdc', '--declare', 'decl.yaml'],
                text=True, capture_output=True, cwd=tmp, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            doc = json.loads(Path(tmp, 'out/cdc_report.json').read_text())
            by_src = {c['source']: c for c in doc['crossings'] if c['rule'] == 'Ac_cdc01'}
            self.assertEqual(by_src['top.u_reg.val_a']['declaration']['id'], 'DECL-A')
            self.assertEqual(by_src['top.u_reg.val_b']['declaration']['id'], 'SGDC-QUASI-STATIC-4')
            self.assertEqual(doc['unused_declarations'], [])

    SGDC_TRANSFER = """
typedef struct packed { logic flag; logic [1:0] mode; } config_t;
module top(input logic clk_a, clk_b, d, req, input config_t cfg, input logic [1:0] mode, output logic data_b);
  logic data_a;
  wire enable = 1'b1;
  always_ff @(posedge clk_a) data_a <= d;
  always_ff @(posedge clk_b) if (enable && req && mode[1] && cfg.flag) data_b <= data_a;
endmodule"""
    SGDC_CLOCKS = "current_design top\nclock -name clk_a -domain A -period 10\nclock -name clk_b -domain B -period 13\n"

    def test_sgdc_case_assumption_survives_early_exclusion(self):
        for combined in (False, True):
            for level, status in ((0, "proven"), (1, "violated")):
                with self.subTest(combined=combined, level=level):
                    sgdc = self.SGDC_CLOCKS + f"set_case_analysis -name req -value {level}\n"
                    result = self.run_case(self.SGDC_TRANSFER, sgdc, sgdc=True, combined=combined)
                    row, = [r for r in result["crossings"] if r["source"] == "top.data_a" and r["dest"] == "top.data_b"]
                    hold = row["hold_check"]
                    self.assertEqual(hold["status"], status)
                    assumption = f"SGDC set_case_analysis fixes top.req to {level}."
                    self.assertEqual(hold["assumptions"].count(assumption), 1)
                    if not level:
                        self.assertIn("mode", row["recommendation"].lower())

    def test_sgdc_case_requires_a_real_single_bit(self):
        for path in ("missing", "req.missing", "mode", "mode[2]", "cfg.missing", "cfg.mode", "cfg.mode[4]"):
            with self.subTest(path=path):
                result = self.run_case(self.SGDC_TRANSFER,
                                       self.SGDC_CLOCKS + f"set_case_analysis -name {path} -value 0\n", sgdc=True)
                self.assertNotIn("clock_case_analysis", result)
                self.assertTrue(any(c["rule"] == "Setup_port" and path in c["rationale"] for c in result["crossings"]))
                row, = [c for c in result["crossings"] if c["source"] == "top.data_a" and c["dest"] == "top.data_b"]
                self.assertEqual(row["hold_check"]["status"], "violated")

        for path in ("req", "mode[1]", "cfg.flag", "cfg.mode[1]"):
            with self.subTest(path=path):
                result = self.run_case(self.SGDC_TRANSFER,
                                       self.SGDC_CLOCKS + f"set_case_analysis -name {path} -value 1\n", sgdc=True)
                self.assertEqual(result.get("clock_case_analysis"), {f"top.{path}": 1})
                self.assertFalse(any(c["rule"] == "Setup_port" for c in result["crossings"]))

    def test_sgdc_case_rejects_contradictions_before_folding(self):
        for combined in (False, True):
            for driver, commands in (
                ("1'b1", "set_case_analysis -name enable -value 0"),
                ("~mode[1]", "set_case_analysis -name mode[1] -value 0\nset_case_analysis -name enable -value 0"),
            ):
                with self.subTest(combined=combined, driver=driver):
                    rtl = self.SGDC_TRANSFER.replace("1'b1", driver).replace("&& mode[1]", "")
                    result = self.run_case(rtl, self.SGDC_CLOCKS + commands, sgdc=True, combined=combined)
                    self.assertNotIn("clock_case_analysis", result)
                    self.assertTrue(any(c["rule"] == "Setup_port" and "conflict" in c["rationale"]
                                        for c in result["crossings"]))
                    row, = [c for c in result["crossings"] if c["source"] == "top.data_a" and c["dest"] == "top.data_b"]
                    self.assertEqual((row["category"], row["hold_check"]["status"]), ("VIOLATION", "violated"))

    def test_sgdc_case_cannot_freeze_a_reset_alias_or_field(self):
        for reset, target in (("req", "req"), ("req", "enable"), ("mode", "mode[1]")):
            with self.subTest(reset=reset, target=target):
                rtl = self.SGDC_TRANSFER.replace("1'b1", "~req").replace("&& req", "")
                case = f"reset -name {reset} -value 0 -sync\nset_case_analysis -name {target} -value 0\n"
                result = self.run_case(rtl, self.SGDC_CLOCKS + case, sgdc=True)
                self.assertNotIn("clock_case_analysis", result)
                self.assertTrue(any(c["rule"] == "Setup_port" and "conflict" in c["rationale"]
                                    for c in result["crossings"]))

    def test_sgdc_case_cannot_prove_its_own_endpoint(self):
        for width, select in (("", ""), ("[1:0] ", "[0]")):
            rtl = self.SGDC_TRANSFER.replace("logic data_a;", f"logic {width}data_a;")
            rtl = rtl.replace("data_b <= data_a;", f"data_b <= data_a{select};")
            for target in (f"data_a{select}", "data_b"):
                with self.subTest(target=target):
                    result = self.run_case(rtl, self.SGDC_CLOCKS + f"set_case_analysis -name {target} -value 0\n",
                                           sgdc=True, extended=False)
                    row, = [c for c in result["crossings"] if c["source"] == "top.data_a" and c["dest"] == "top.data_b"]
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertNotEqual(row["hold_check"]["status"], "proven")

    def test_sgdc_internal_reset_and_case_analysis_enable_hold_proof_with_assumptions(self):
        # A handshake transfer whose reset comes from an internal reset controller
        # and whose receiver clock passes through a latched clock gate enabled by
        # a power-up FSM. Declaring the internal reset and post-reset clock gate
        # enable in SGDC lets hold_search prove mux_sync and record the assumptions.
        rtl = """
module icg(input logic clk_i, en_i, output logic clk_o);
  logic en_latch;
  always_latch if (!clk_i) en_latch <= en_i;
  assign clk_o = clk_i & en_latch;
endmodule
module top(input logic clk_a, clk_b, boot_i, send, d, output logic data_b);
  logic [15:0] pwr_cnt;
  logic int_rst_n, cg_en;
  always_ff @(posedge clk_a) begin
    pwr_cnt <= pwr_cnt + 16'd1;
    int_rst_n <= boot_i & (pwr_cnt == 16'hffff);
    cg_en <= (pwr_cnt == 16'hffff);
  end
  logic clk_b_gated;
  icg u_cg(.clk_i(clk_b), .en_i(cg_en), .clk_o(clk_b_gated));

  logic req, ack, a1, a2, b1, b2, data_a;
  wire ready = req == a2;
  always_ff @(posedge clk_a or negedge int_rst_n)
    if (!int_rst_n) begin req <= 0; data_a <= 0; a1 <= 0; a2 <= 0; end
    else begin
      a1 <= ack; a2 <= a1;
      if (send && ready) begin req <= ~req; data_a <= d; end
    end
  always_ff @(posedge clk_b_gated or negedge int_rst_n)
    if (!int_rst_n) begin ack <= 0; data_b <= 0; b1 <= 0; b2 <= 0; end
    else begin
      b1 <= req; b2 <= b1; ack <= b2;
      if (b2 != ack) data_b <= data_a;
    end
endmodule"""
        base_sgdc = "current_design top\nclock -name clk_a -domain A -period 10\nclock -name clk_b -domain B -period 13\n"
        # Without SGDC reset/case assumptions, the power-up counter blocks hold proof.
        base = self.run_case(rtl, base_sgdc, sgdc=True, extended=False)
        row_base, = [c for c in base['crossings'] if c['source'] == 'top.data_a' and c['dest'] == 'top.data_b']
        self.assertEqual(row_base['hold_check']['status'], 'unproven')

        # With SGDC internal reset + set_case_analysis on the clock gate enable,
        # hold_search proves the handshake and records both assumptions explicitly.
        full_sgdc = (base_sgdc
                     + "reset -name top.int_rst_n -value 0 -async\n"
                     + "set_case_analysis -name u_cg/en_i -value 1\n")
        proved = self.run_case(rtl, full_sgdc, sgdc=True, extended=False)
        row, = [c for c in proved['crossings'] if c['source'] == 'top.data_a' and c['dest'] == 'top.data_b']
        self.assertEqual((row['category'], row['sync_type'], row['hold_check']['status']),
                         ('INFO', 'mux_sync', 'proven'))
        assumptions = "\n".join(row['hold_check']['assumptions'])
        self.assertIn('SGDC reset top.int_rst_n', assumptions)
        self.assertIn('SGDC set_case_analysis fixes top.u_cg.en_i to 1', assumptions)
        self.assertEqual(proved['clock_case_analysis'], {'top.u_cg.en_i': 1})

        # Also check synchronous internal reset (-sync): no async-guard warning.
        sync_rtl = rtl.replace('or negedge int_rst_n', '')
        sync_sgdc = (base_sgdc
                     + "reset -name top.int_rst_n -value 0 -sync\n"
                     + "set_case_analysis -name u_cg/en_i -value 1\n")
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'top.sv').write_text(sync_rtl)
            Path(tmp, 'c.sgdc').write_text(sync_sgdc)
            proc = subprocess.run(
                [BIN, 'cdc', '--top', 'top', 'top.sv', '-o', 'out', '--format', 'json', '--sgdc', 'c.sgdc'],
                text=True, capture_output=True, cwd=tmp, check=False)
            self.assertNotIn('no matching asynchronous reset guard', proc.stderr)
            doc = json.loads(Path(tmp, 'out/cdc_report.json').read_text())
            srow, = [c for c in doc['crossings'] if c['source'] == 'top.data_a' and c['dest'] == 'top.data_b']
            self.assertEqual((srow['category'], srow['sync_type'], srow['hold_check']['status']),
                             ('INFO', 'mux_sync', 'proven'))
            self.assertIn('SGDC synchronous reset top.int_rst_n', "\n".join(srow['hold_check']['assumptions']))

        # Unresolved set_case_analysis warns and adds Setup_port under --extended-checks.
        bad_ca = self.run_case(rtl, base_sgdc + "set_case_analysis -name u_cg.missing_en -value 1\n",
                               sgdc=True, extended=True)
        self.assertTrue(any(c['rule'] == 'Setup_port' and 'missing_en' in c['rationale']
                            for c in bad_ca['crossings']))

    def test_sgdc_quasi_static_resolves_auxiliary_dependency_without_self_proof(self):
        # Handshake payload_a -> data_b is protected, but the sender FSM also
        # reads an unsynchronized CSR (u_reg.en_mask_q) from domain B. Declaring
        # u_reg.* quasi_static clears the auxiliary dependency for payload_a -> data_b
        # (with explicit assumption) while never claiming proven for u_reg.en_mask_q itself.
        rtl = """
module csr(input logic clk_b, rst_n, we, wdata, output logic en_mask_q);
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) en_mask_q <= 0;
    else if (we) en_mask_q <= wdata;
endmodule
module top(input logic clk_a, clk_b, rst_n, we, wdata, trig, d, output logic data_b);
  logic en_mask_q;
  csr u_reg(clk_b, rst_n, we, wdata, en_mask_q);
  logic req, ack, a1, a2, b1, b2, payload_a;
  wire ready = req == a2;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) begin req <= 0; payload_a <= 0; a1 <= 0; a2 <= 0; end
    else begin
      a1 <= ack; a2 <= a1;
      if (trig && en_mask_q && ready) begin req <= ~req; payload_a <= d; end
    end
  always_ff @(posedge clk_b or negedge rst_n)
    if (!rst_n) begin ack <= 0; data_b <= 0; b1 <= 0; b2 <= 0; end
    else begin
      b1 <= req; b2 <= b1; ack <= b2;
      if (b2 != ack) data_b <= payload_a;
    end
endmodule"""
        clocks = ("current_design top\nclock -name clk_a -domain A -period 10\n"
                  "clock -name clk_b -domain B -period 13\nreset -name rst_n -value 0 -async\n")
        without = self.run_case(rtl, clocks, sgdc=True, extended=False)
        p_without, = [c for c in without['crossings'] if c['source'] == 'top.payload_a' and c['dest'] == 'top.data_b']
        self.assertEqual(p_without['hold_check']['status'], 'unproven')

        with_qs = self.run_case(rtl, clocks + "quasi_static -name u_reg.*\n", sgdc=True, extended=False)
        p_with, = [c for c in with_qs['crossings'] if c['source'] == 'top.payload_a' and c['dest'] == 'top.data_b']
        self.assertEqual((p_with['category'], p_with['sync_type'], p_with['hold_check']['status']),
                         ('INFO', 'mux_sync', 'proven'))
        self.assertIn('SGDC quasi_static u_reg.en_mask_q', "\n".join(p_with['hold_check']['assumptions']))
        # The CSR crossing itself must downgrade via declaration, never via hold_check: proven.
        csr_rows = [c for c in with_qs['crossings'] if c['source'] == 'top.u_reg.en_mask_q' and c['rule'] == 'Ac_cdc01']
        self.assertTrue(csr_rows)
        for crow in csr_rows:
            self.assertEqual(crow['category'], 'INFO')
            self.assertEqual(crow['declaration']['kind'], 'quasi-static')
            self.assertNotEqual((crow.get('hold_check') or {}).get('status'), 'proven')

        # Bit positions follow the packed declaration, including ascending ranges.
        for direction, needed, other in (('[2:0]', 2, 0), ('[0:2]', 0, 2)):
            vector = (rtl.replace('output logic en_mask_q', f'output logic {direction} en_mask_q')
                      .replace('  logic en_mask_q;', f'  logic {direction} en_mask_q;')
                      .replace('<= wdata;', "<= {3{wdata}};")
                      .replace('&& en_mask_q &&', f'&& en_mask_q[{needed}] &&'))
            for select, valid in ((f'[{needed}]', True), (f'[{other}]', False),
                                  (f'[{needed}:1]', True), (f'[1:{other}]', False)):
                with self.subTest(direction=direction, select=select):
                    pattern = 'u_reg.en_mask_q' + select
                    out = self.run_case(vector, clocks + 'quasi_static -name ' + pattern, sgdc=True, extended=False)
                    row, = [r for r in out['crossings'] if r['dest'] == 'top.data_b' and r['source'] == 'top.payload_a']
                    self.assertEqual(row['hold_check']['status'], 'proven' if valid else 'unproven')
                    self.assertEqual(len(out['unused_declarations']), int(not valid))
                    if valid:
                        self.assertIn(f'en_mask_q[{needed}]', ' '.join(row['hold_check']['assumptions']))
                    self.assertFalse(any(r.get('declaration') for r in out['crossings']
                                         if r['source'] == 'top.u_reg.en_mask_q'))

    def test_indexed_clock_exceptions_apply_to_exact_lanes(self):
        rtl = TWO.replace('clk_a, aclk, d', '[1:0] clk, input logic d').replace(
            'logic s;', 'logic s; wire clk_a=clk[0], aclk=clk[1];')
        clocks = """create_clock -period 10 [get_ports {clk[0]}]
create_generated_clock -divide_by 2 -source [get_clocks {clk[0]}] [get_ports {clk[1]}]
set_false_path -from [get_clocks {clk[0]}] -to [get_clocks {clk[1]}]
set_max_delay 3 -from [get_clocks {clk[0]}] -to [get_clocks {clk[1]}]
"""
        for group in ('-group {clk[0]} -group {clk[1]}',
                      '-group [get_clocks {clk[0]}] -group [get_clocks {clk[1]}]'):
            for extended in (True, False):
                with self.subTest(group=group, extended=extended):
                    out = self.run_case(rtl, clocks + 'set_clock_groups -asynchronous ' + group, extended=extended)
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    row, = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
                    self.assertTrue(row['sdc_false_path'])
                    self.assertEqual(row['sdc_max_delay_constraint_ns'], 3)
        for bad in ('clk[*]', 'clk[0:1]', 'clk[$i]', 'clk[0] missing'):
            with self.subTest(bad=bad):
                out = self.run_case(rtl, clocks + 'set_clock_groups -asynchronous -group {' + bad +
                                    '} -group {clk[1]}')
                self.assertEqual(self.data(out), [('divided', 'CAUTION')])
                self.assertIn('Setup_constraint', [c['rule'] for c in out['crossings']])

    def test_selector_whitespace_preserves_source_kind(self):
        for selector in ('[get_clocks\tA ]', '[get_ports  {clk_fast} ]', '[get_pins  u_div/clk_i ]'):
            with self.subTest(selector=selector):
                out = self.divider(source=selector)
                self.assertEqual(self.data(out), [('divided', 'CAUTION')])
        self.assertEqual(self.data(self.divider(source='[get_clocks\tclk_fast]')),
                         [('asynchronous', 'VIOLATION')])

    def test_ambiguous_generated_clock_stays_unresolved(self):
        for option in ('-divide_by 2 -divide_by 3', '-multiply_by 2 -multiply_by 3',
                       '-source [get_clocks A] -divide_by 2'):
            with self.subTest(option=option):
                out = self.divider(ratio=option)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertIn('Setup_clock', [c['rule'] for c in out['crossings']])

    def test_partial_exceptions_do_not_apply_to_the_whole_pair(self):
        clocks = """create_clock -name A -period 10 [get_ports clk_a]
create_clock -name B -period 20 [get_ports aclk]
"""
        for extra in ('-through [get_pins u/path]', '-from [get_clocks A]', '-setup', '-rise'):
            with self.subTest(extra=extra):
                out = self.run_case(TWO, clocks + f'set_false_path -from [get_clocks A] -to [get_clocks B] {extra}')
                row, = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
                self.assertFalse(row['sdc_false_path'])
                self.assertIn('Setup_false_path', [c['rule'] for c in out['crossings']])
        for flags in ('-asynchronous -physically_exclusive', '-logically_exclusive -asynchronous'):
            out = self.run_case(TWO, clocks + f'set_clock_groups {flags} -group A -group B')
            self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
            self.assertIn('Setup_constraint', [c['rule'] for c in out['crossings']])

    def test_declared_group_and_timing_exceptions_ignore_shadow_names(self):
        rtl = DIV.replace('clk_fast, rst_n, d_i', 'clk_fast, clk_other, rst_n, d_i').replace(
            'logic fast_q;', '''logic fast_q, extra, capture;
    always_ff @(posedge clk_other) extra <= d_i;
    always_ff @(posedge clk_slow) capture <= extra;''')
        clocks = """create_clock -name clk_other -period 10 [get_ports clk_fast]
create_generated_clock -name B -source [get_clocks clk_other] -divide_by 2 [get_pins u_div/clk_o]
set_false_path -from [get_clocks clk_other] -to [get_clocks B]
set_max_delay 4 -from [get_clocks clk_other] -to [get_clocks B]
"""
        for kind, category in [('asynchronous', 'VIOLATION'), ('physically_exclusive', 'CAUTION')]:
            with self.subTest(kind=kind):
                out = self.run_case(rtl, clocks + f'set_clock_groups -{kind} -group clk_other -group B')
                data = {c['source']: c for c in out['crossings'] if c['rule'] == 'Ac_cdc01'}
                src, other = data['top.fast_q'], data['top.extra']
                self.assertEqual((src['relationship'], src['category']), (kind, category))
                self.assertEqual((other['relationship'], other['category']), ('asynchronous', 'VIOLATION'))
                self.assertTrue(src['sdc_false_path'])
                self.assertFalse(other['sdc_false_path'])
                self.assertEqual(src['sdc_max_delay_constraint_ns'], 4)
                self.assertIsNone(other['sdc_max_delay_constraint_ns'])
                self.assertFalse([c for c in out['crossings'] if c['rule'].startswith('Setup_')])
        unused = self.run_case(rtl.replace('q_o <= fast_q', 'q_o <= d_i'), clocks)
        self.assertIn('Setup_false_path', [c['rule'] for c in unused['crossings']])
        self.assertIn('Setup_constraint', [c['rule'] for c in unused['crossings']])

    def test_yaml_and_constraint_clock_share_one_target(self):
        yaml = """clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 100MHz
      - signal: aclk
        frequency: 100MHz
"""
        tagged = SGDC.replace('clk_a ', 'clk_a -tag A ').replace('aclk ', 'aclk -tag B ')
        sdc = """create_clock -name A -period 10 [get_ports top/clk_a]
create_clock -name B -period 10 [get_ports aclk]
"""
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp, 'clocks.yaml')
            for text, sgdc, groups, expected in (
                (tagged, True, '', []),
                (tagged, True, 'async: [[clk_a, aclk]]', [('asynchronous', 'VIOLATION')]),
                (tagged + 'sg_clock_group -group1 A -group2 B', True,
                 'related: [[clk_a, aclk]]', [('asynchronous', 'VIOLATION')]),
                (sdc + 'set_clock_groups -asynchronous -group A -group B', False,
                 'related: [[clk_a, aclk]]', [('asynchronous', 'VIOLATION')]),
                (sdc + 'set_clock_groups -physically_exclusive -group A -group B', False,
                 '', [('physically_exclusive', 'CAUTION')]),
            ):
                with self.subTest(text=text, groups=groups):
                    path.write_text(yaml + ('domain_groups:\n  ' + groups + '\n' if groups else ''))
                    out = self.run_case(TWO, text, sgdc=sgdc, extra=('--clock-yaml', path))
                    self.assertEqual(self.data(out), expected)
                    self.assertEqual(sorted((c['source'], c['flops']) for c in out['structural']['clocks']),
                                     [('A', 1), ('B', 1)])
                    self.assertNotIn('Setup_clock', [c['rule'] for c in out['crossings']])
                    if groups.startswith('related'):
                        self.assertIn('Setup_constraint', [c['rule'] for c in out['crossings']])

    def test_bus_alias_keeps_declared_clocks(self):
        rtl = TWO.replace('clk_a, aclk, d', '[1:0] clk, input logic d').replace(
            'logic s;', 'logic s; wire clk_a=clk[0], aclk=clk[1];')
        sdc = """create_clock -name C0 -period 5 [get_ports {clk[0]}]
create_clock -name C1 -period 12 [get_ports {clk[1]}]
set_clock_groups -physically_exclusive -group {C0} -group {C1}"""
        result = self.run_case(rtl, sdc)
        self.assertEqual(self.data(result), [('physically_exclusive', 'CAUTION')])
        self.assertEqual({c['source']: c['period_ns'] for c in result['structural']['clocks'] if c['flops']},
                         {'C0': 5, 'C1': 12})
        invalid = self.run_case(rtl, sdc.replace('clk[1]', 'clk[7]'))
        self.assertTrue(any(c['rule'] == 'Setup_port' for c in invalid['crossings']))

    def test_shadowed_clock_bus_uses_connected_lane(self):
        rtl = """module ff(input logic [1:0] clk, input logic d, output logic q);
  if (1) begin : g
    always_ff @(posedge clk[0]) q <= d;
  end
endmodule
module top(input logic [1:0] clk, other, input logic d, output logic q);
  logic s;
  always_ff @(posedge clk[0]) s <= d;
  ff u(ACTUAL, s, q);
endmodule"""
        declarations = (('clk[0]', 'M', 10), ('clk[1]', 'I', 12), ('other[0]', 'S', 14))
        for sgdc in (False, True):
            text = '\n'.join(f'clock -name {pin} -domain {tag} -tag {tag} -period {period}' if sgdc else
                             f'create_clock -name {tag} -period {period} [get_ports {{{pin}}}]'
                             for pin, tag, period in declarations)
            for expr, domain in [('clk', 'M'), ('other', 'S'), ('{clk[0], clk[1]}', 'I')]:
                for extended in (False, True):
                    with self.subTest(expr=expr, sgdc=sgdc, extended=extended):
                        result = self.run_case(rtl.replace('ACTUAL', expr), text, sgdc=sgdc, extended=extended)
                        self.assertEqual(self.data(result), [] if domain == 'M' else [('asynchronous', 'VIOLATION')])
                        if domain != 'M':
                            row, = [c for c in result['crossings'] if c['rule'] == 'Ac_cdc01']
                            self.assertEqual((row['source_domain'], row['dest_domain']), ('M', domain))

    def test_vector_copies_preserve_declared_order(self):
        rtl = """module ff(input logic [3:4] bus, input logic d, output logic q);
  always_ff @(posedge bus[4]) q <= d;
endmodule
module top(input logic [7:4] clks, input logic d, output logic q);
  logic s;
  always_ff @(posedge clks[4]) s <= d;
  logic [5:6] copy;
  DRIVER
  ff u(copy, s, q);
endmodule"""
        text = """clock -name clks[4] -domain D -tag A
clock -name clks[5] -domain D -tag B
clock -name clks[6] -domain E -tag C"""
        for driver in ('assign', 'always_comb'):
            for expr, domain in [('clks[5:4]', 'A'), ('clks[6:5]', 'B'), ('clks[7:6]', 'C')]:
                with self.subTest(driver=driver, expr=expr):
                    result = self.run_case(rtl.replace('DRIVER', f'{driver} copy = {expr};'), text, sgdc=True)
                    self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')] if domain == 'C' else [])
                    self.assertEqual({c['source'] for c in result['structural']['clocks'] if c['flops']},
                                     {'A', domain})

    def test_bundle_clock_does_not_depend_on_field_name(self):
        rtl = """typedef struct packed {logic c, spare;} bundle;
module ff(input bundle b, input logic d, output logic q);
  always_ff @(posedge b.c) q <= d;
endmodule
module top(input bundle b, alt, input logic d, output logic q);
  logic s;
  always_ff @(posedge b.c) s <= d;
  ff u(ACTUAL, s, q);
endmodule"""
        for actual in ('b', 'alt'):
            text = 'clock -name b.c -domain D -tag M\nclock -name alt.c -domain E -tag S'
            out = self.run_case(rtl.replace('ACTUAL', actual), text, sgdc=True)
            self.assertEqual(self.data(out), [] if actual == 'b' else [('asynchronous', 'VIOLATION')])
            if actual == 'alt':
                self.assertEqual({c['source'] for c in out['structural']['clocks'] if c['flops']}, {'M', 'S'})

    def test_divider_does_not_override_child_with_same_port_name(self):
        rtl = """module ff(input logic clk, d, output logic q);
  always_ff @(posedge clk) q <= d;
endmodule
module top(input logic clk_in, other, d, output logic q);
  logic s, clk;
  always_ff @(posedge clk_in) clk <= ~clk;
  always_ff @(posedge clk) s <= d;
  ff u(other, s, q);
endmodule"""
        text = """create_clock -name P -period 10 [get_ports clk_in]
create_clock -name S -period 15 [get_ports other]
create_generated_clock -name C -source [get_ports clk_in] -divide_by 2 [get_pins top.clk]"""
        out = self.run_case(rtl, text)
        self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
        row, = [c for c in out['crossings'] if c['rule'] == 'Ac_cdc01']
        self.assertEqual((row['source_domain'], row['dest_domain']), ('C', 'S'))

    def test_divider_pin_spelling_preserves_async_exception(self):
        rtl = """module div(input logic clk_i, d, output logic clk_o, q);
  always_ff @(posedge clk_i) clk_o <= ~clk_o;
  always_ff @(posedge clk_o) q <= d;
endmodule
module top(input logic clk_in, d, output logic q, clk_o);
  logic s;
  always_ff @(posedge clk_in) s <= d;
  div u_div(clk_in, s, clk_o, q);
endmodule"""
        for pin in ('u_div/clk_o', 'u_div.clk_o', 'top/u_div/clk_o', 'top.u_div.clk_o'):
            with self.subTest(pin=pin):
                text = f"""create_clock -name P -period 10 [get_ports clk_in]
create_generated_clock -name C -source [get_ports clk_in] -divide_by 2 [get_pins {pin}]
set_clock_groups -asynchronous -group P -group C"""
                out = self.run_case(rtl, text)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertEqual({c['source'] for c in out['structural']['clocks'] if c['flops']}, {'P', 'C'})

    def test_shared_clock_through_bundle_outputs(self):
        rtl = """typedef struct packed {logic clk_x, clk_y;} clocks_t;
module gen(input logic a, b, en, output clocks_t c);
  wire w = en ? a : b;
  assign c.clk_x = w;
  assign c.clk_y = OTHER;
endmodule
module top(input logic clk_a, clk_b, d, en, output logic q);
  clocks_t clocks;
  gen g(clk_a, clk_b, en, clocks);
  logic s;
  always_ff @(posedge clocks.clk_x) s <= d;
  always_ff @(posedge clocks.clk_y) q <= s;
endmodule"""
        for other in ('w', 'b'):
            with self.subTest(other=other):
                out = self.run_case(rtl.replace('OTHER', other), '')
                self.assertEqual(self.data(out), [] if other == 'w' else [('asynchronous', 'VIOLATION')])
                self.assertEqual({c['dest'] for c in out['crossings'] if c['rule'] == 'Ac_cdc05'},
                                 {'top.s', 'top.q'} if other == 'w' else {'top.s'})

    def test_clock_mux_discovered_on_event_control(self):
        rtl = """module top(input logic clk_a, clk_b, sel, d, output logic q);
  logic Y;
  assign Y = sel ? clk_a : clk_b;
  always_ff @(posedge Y) q <= d;
endmodule"""
        for wire in ('clk_mux', 'mux_y'):
            for extended in (False, True):
                with self.subTest(wire=wire, extended=extended):
                    case = rtl.replace('Y', wire)
                    for design, flags, expected in (
                        (case, (), [(f'top.{wire}', 'top.q', 'VIOLATION')]),
                        (case, ('--no-check-clock-mux',), []),
                        (case.replace('sel ?', "1'b0 ?"), (), []),
                        (case.replace('sel ? clk_a : clk_b', '~clk_a'), (), []),
                    ):
                        out = self.run_case(design, '', extended=extended, extra=flags)
                        self.assertEqual([(r['source'], r['dest'], r['category'])
                                          for r in out['crossings'] if r['rule'] == 'Ac_cdc05'], expected)

    def test_mux_and_gate_drivers_survive_clock_aliases(self):
        rtl = """module top(input logic clk_a, clk_b, sel, d, output logic q, r);
  wire [1:0] bus = {clk_a, clk_b};
  DRIVER
  wire copy = y;
  wire ck = copy;
  always_ff @(posedge ck) q <= d;
  if (1) begin : other
    wire y = clk_a;
    always_ff @(posedge y) r <= d;
  end
endmodule"""
        for driver in (
            'wire y = $unsigned(sel ? clk_a : clk_b);',
            'wire y = $signed(sel ? clk_a : clk_b);',
            'wire y = bus[sel];',
            'logic y; always_comb case (sel) 1: y = clk_a; default: y = clk_b; endcase',
            'wire y = ~(sel ? clk_a : clk_b);',
            'wire y = clk_a & sel;',
            'wire y = clk_a | sel;',
            'wire y = clk_a ^ sel;',
        ):
            for extended in (False, True):
                with self.subTest(driver=driver, extended=extended):
                    case = rtl.replace('DRIVER', driver)
                    out = self.run_case(case, '', extended=extended)
                    self.assertEqual([(c['source'], c['dest']) for c in out['crossings']
                                      if c['rule'] == 'Ac_cdc05'], [('top.ck', 'top.q')])
                    # Keep the clock running in the tied control.
                    tie = 0 if '|' in driver else 1
                    tied = case.replace('clk_b, sel, d', 'clk_b, d').replace(
                        '  wire [', f"  wire sel = 1'b{tie}; wire [")
                    for design, flags in ((case, ('--no-check-clock-mux',)), (tied, ())):
                        out = self.run_case(design, '', extended=extended, extra=flags)
                        self.assertFalse([c for c in out['crossings'] if c['rule'] == 'Ac_cdc05'])

    def test_runtime_selector_before_clock_gate_or_port(self):
        rtl = """module receiver(input logic c, d, output logic q);
  always_ff @(posedge c) q <= d;
endmodule
module top(input logic clk_a, clk_b, sel, en, d, output logic q);
  wire [1:0] bus = {clk_a, clk_b};
  BODY
endmodule"""
        for source in ('bus[sel]', '$unsigned(sel ? clk_a : clk_b)', 'clk_a & sel', 'case', 'alias'):
            for gate in (False, True):
                if source == 'alias':
                    body = 'wire x = sel ? clk_a : clk_b; wire y = x;'
                    clock = 'y'
                elif source == 'case':
                    body = 'logic y; always_comb case (sel) 1: y=clk_a; default: y=clk_b; endcase'
                    clock = 'y'
                else:
                    body = f'wire y = {source};' if gate else ''
                    clock = 'y' if gate else source
                if gate:
                    body += ' logic e; always_latch if (!y) e <= en; wire g = y & e;'
                    body += ' always_ff @(posedge g) q <= d;'
                else:
                    body += f' receiver u({clock}, d, q);'
                for extended in (False, True):
                    with self.subTest(source=source, gate=gate, extended=extended):
                        case = rtl.replace('BODY', body)
                        tied = case.replace('clk_b, sel, en', 'clk_b, en').replace(
                            '  wire [', "  wire sel = 1'b1; wire [")
                        for design, expected in ((case, ['top.q' if gate else 'top.u.q']), (tied, [])):
                            result = self.run_case(design, '', extended=extended)
                            self.assertEqual([c['dest'] for c in result['crossings']
                                              if c['rule'] == 'Ac_cdc05'], expected)

    MODES = """module route(input wire a, b, mode, output wire y);
  assign y = mode ? b : ~a;
endmodule
module top(input logic clk_a, clk_b, scan, d, input logic [1:0] bus, output logic q);
  wire n;
  route u(clk_a, clk_b, scan, n);
  logic p;
  always_ff @(posedge clk_a) p <= d;
  always_ff @(posedge n) q <= p;
endmodule"""

    def test_sdc_fixed_mode_and_switching_mode(self):
        for extended in (False, True):
            free = self.run_case(self.MODES, '', extended=extended)
            self.assertTrue(any(c['rule'] == 'Ac_cdc05' for c in free['crossings']))
            self.assertNotIn('clock_case_analysis', free)
            for target, path in (('get_ports scan', 'top.scan'), ('get_ports {top.scan}', 'top.scan'),
                                 ('get_pins u/mode', 'top.u.mode'), ('get_pins top.u.mode', 'top.u.mode')):
                for mode, expected in ((0, [('same_source', 'CAUTION')]), (1, [('asynchronous', 'VIOLATION')])):
                    with self.subTest(target=target, mode=mode, extended=extended):
                        text = f'set_case_analysis {mode} [{target}]'
                        out = self.run_case(self.MODES, text, extended=extended)
                        self.assertEqual(self.data(out), expected)
                        self.assertFalse([r for r in out['crossings'] if r['rule'] == 'Ac_cdc05'])
                        self.assertEqual(out['clock_case_analysis'], {path: mode})
                        self.assertFalse([r for r in out['crossings'] if r['rule'].startswith('Setup_')])

    def test_case_analysis_is_exact_and_fails_closed(self):
        for text in ('X [get_ports scan]', '1 [get_ports sc*]', '0 [get_ports {scan d}]',
                     '1 [get_ports bus]', '0 [get_ports q]', '0 [get_ports missing]',
                     '1 [get_pins scan]', '0 [get_ports u/mode]', '0 [get_nets u/mode]',
                     '1 [get_ports $mode]', '1 [get_ports scan] extra',
                     '1 [get_ports scan]; set_case_analysis X [get_ports scan]',
                     '1 [get_ports scan]; set_case_analysis 0 [get_ports top/scan]',
                     '1 [get_ports scan]; set_case_analysis 0 [get_pins u/mode]'):
            with self.subTest(text=text):
                out = self.run_case(self.MODES, 'set_case_analysis ' + text)
                self.assertNotIn('clock_case_analysis', out)
                self.assertTrue(any(r['rule'].startswith('Setup_') and 'set_case_analysis' in r['rationale']
                                    for r in out['crossings']))
                self.assertTrue(any(r['rule'] == 'Ac_cdc05' for r in out['crossings']))

    def test_case_analysis_preserves_rtl_tie_and_unrelated_crossing(self):
        rtl = self.MODES.replace('clk_b, scan, n', "clk_b, 1'b1, n")
        out = self.run_case(rtl, 'set_case_analysis 0 [get_pins u/mode]')
        self.assertNotIn('clock_case_analysis', out)
        self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
        self.assertTrue(any('conflict' in r['rationale'] for r in out['crossings']))
        rtl = self.MODES.replace('~a;', 'a;').replace('output logic q', 'output logic q, r')
        rtl = rtl.replace('q <= p;', 'q <= p; always_ff @(posedge clk_b) r <= p;')
        out = self.run_case(rtl, 'set_case_analysis 0 [get_ports scan]', combined=True)
        self.assertEqual([(r['dest'], r['category']) for r in out['crossings'] if r['rule'] == 'Ac_cdc01'],
                         [('top.r', 'VIOLATION')])
        self.assertEqual(out['clock_case_analysis'], {'top.scan': 0})

    def test_clock_phase_through_trusted_mux_with_inactive_branch(self):
        rtl = """module CELL(input wire a, b, sel, output wire y);
  assign y = sel ? b : a;
endmodule
module wrapper(input wire ci, bypass, output wire co);
  if (1) begin : active
    CELL m(~ci, ci, bypass, co);
  end else begin : unused
    assign co = ci;
  end
endmodule
module top(input logic clk_a, scan, d, output logic q);
  wire n;
  wrapper u(clk_a, scan, n);
  logic p;
  always_ff @(posedge clk_a) p <= d;
  always_ff @(posedge n) q <= p;
endmodule"""
        for cell, flags in (('prim_clock_mux2', ()), ('switch2', ('--glitch-free-mux-cell', 'switch2')),
                            ('raw', ())):
            for extended in (False, True):
                for mode, data in (('', [('asynchronous', 'VIOLATION')]),
                                   ('0', [('same_source', 'CAUTION')]), ('1', [])):
                    with self.subTest(cell=cell, extended=extended, mode=mode):
                        text = f'set_case_analysis {mode} [get_pins u/bypass]' if mode else ''
                        result = self.run_case(rtl.replace('CELL', cell), text, extra=flags, extended=extended)
                        self.assertEqual(self.data(result), data)
                        self.assertEqual([c['dest'] for c in result['crossings'] if c['rule'] == 'Ac_cdc05'],
                                         ['top.q'] if cell == 'raw' and not mode else [])

    def test_clock_phase_from_deep_input_or_declared_pin(self):
        rtl = """module stage(input wire ci, d, output logic q);
  wire n = ~ci;
  logic p;
  always_ff @(posedge ci) p <= d;
  always_ff @(posedge n) q <= p;
endmodule
module top(input logic tck, alt, scan, d, output logic q);
  wire through = scan ? alt : tck;
  stage u(through, d, q);
endmodule"""
        for sdc in ('set_case_analysis 0 [get_ports scan]',
                    'create_clock -name T -period 12 [get_pins u/ci]'):
            with self.subTest(sdc=sdc):
                self.assertEqual(self.data(self.run_case(rtl, sdc)), [('same_source', 'CAUTION')])
        split = 'create_clock -name T -period 12 [get_pins u/ci]\ncreate_clock -name N -period 8 [get_pins u/n]'
        self.assertEqual(self.data(self.run_case(rtl, split)), [('asynchronous', 'VIOLATION')])

    def test_phase_through_static_one_bit_logic(self):
        rtl = """module top(input logic clk_a, clk_b, sel, d, output logic q);
  wire mode = MODE;
  wire [1:0] bus = {clk_a, clk_b};
  wire n = EXPR;
  logic p;
  always_ff @(posedge clk_a) p <= d;
  always_ff @(posedge n) q <= p;
endmodule"""
        for expr, inverted in (('~(~clk_a)', False), ("clk_a ^ 1'b0", False), ("clk_a ~^ 1'b0", True),
                               ('0 == clk_a', True), ('clk_a ^ mode', True), ('~clk_a & mode', True),
                               ("(mode == 1'b1) ? clk_a : clk_b", False), ('bus[mode]', False)):
            for mode, sdc in (("1'b1", ''), ('sel', 'set_case_analysis 1 [get_ports sel]')):
                with self.subTest(expr=expr, mode=mode):
                    result = self.run_case(rtl.replace('EXPR', expr).replace('MODE', mode), sdc)
                    self.assertEqual(self.data(result), [('same_source', 'CAUTION')] if inverted else [])
                    self.assertFalse([r for r in result['crossings'] if r['rule'] == 'Ac_cdc05'])
            if 'mode' in expr:
                result = self.run_case(rtl.replace('EXPR', expr).replace('MODE', 'sel'), '')
                self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])
                self.assertIn('Ac_cdc05', [r['rule'] for r in result['crossings']])

    def test_comb_clock_drivers_before_a_latched_gate(self):
        rtl = """module top(input logic clk_a, clk_b, sel, en, d, output logic q);
  wire [1:0] bus = {clk_a, clk_b};
  DRIVER
  logic e;
  always_latch if (!y) e <= en;
  wire g = y & e;
  always_ff @(posedge CLOCK) q <= d;
endmodule"""
        for driver in (
            'logic y; always @* case(sel) 1: y=clk_a; default: y=clk_b; endcase',
            'logic y; always @* y = sel ? clk_a : clk_b;',
            'logic y; always_comb begin y=clk_b; if (sel) y=clk_a; end',
            'logic y; always_comb if (sel) begin if (en) y=clk_a; else y=clk_b; end else y=clk_b;',
            "wire y = logic'(sel ? clk_a : clk_b);",
            'wire y = bus[sel+:1];',
            ('function automatic logic pick(input logic s,a,b); return s?a:b; endfunction '
             'wire y = pick(sel,clk_a,clk_b);'),
        ):
            for clock in ('y', 'g'):
                for extended in (False, True):
                    with self.subTest(driver=driver, clock=clock, extended=extended):
                        design = rtl.replace('DRIVER', driver).replace('CLOCK', clock)
                        tied = design.replace('clk_b, sel, en', 'clk_b, en').replace(
                            '  wire [', "  wire sel = 1'b0; wire [")
                        for case, expected in ((design, ['top.q']), (tied, [])):
                            out = self.run_case(case, '', extended=extended)
                            self.assertEqual([r['dest'] for r in out['crossings'] if r['rule'] == 'Ac_cdc05'],
                                             expected)

    def test_signed_clock_index_keeps_negative_lane(self):
        # The high value of a one-bit signed index is -1, not +1.
        rtl = """module top(input logic clk_a, clk_b, d, sel, output logic q);
  wire SIGN [0:0] mode = MODE;
  wire [1:-1] bus = {clk_a, clk_a, clk_b};
  wire n = bus[mode];
  logic p;
  always_ff @(posedge clk_a) p <= d;
  always_ff @(posedge n) q <= p;
endmodule"""
        for sign in ('signed', 'unsigned'):
            for mode, text in (("1'b1", ''), ('sel', 'set_case_analysis 1 [get_ports sel]')):
                with self.subTest(sign=sign, mode=mode):
                    design = rtl.replace('SIGN', sign).replace('MODE', mode)
                    expected = [('asynchronous', 'VIOLATION')] if sign == 'signed' else []
                    self.assertEqual(self.data(self.run_case(design, text)), expected)
                    reverse = design.replace('{clk_a, clk_a, clk_b}', '{clk_b, clk_a, clk_a}')
                    expected = [('asynchronous', 'VIOLATION')] if sign == 'unsigned' else []
                    self.assertEqual(self.data(self.run_case(reverse, text)), expected)

    SPI = """module spi(input logic sck, a, b, d, output logic q);
  logic phase;
  assign phase = a;
  wire idle = b;
  wire launch = (phase ^ idle) ? ~sck : sck;
  wire capture = (phase ^ idle) ? sck : ~sck;
  logic p;
  always_ff @(posedge launch) p <= d;
  always_ff @(posedge capture) q <= p;
endmodule
module top(input logic clk_a, a, b, d, output logic q);
  spi u(clk_a, a, b, d, q);
endmodule"""

    def test_internal_spi_controls_require_both_levels(self):
        for extended in (True, False):
            for phase in (0, 1):
                first = f'set_case_analysis {phase} [get_nets {{u/phase}}]'
                for idle in (0, 1, None):
                    with self.subTest(phase=phase, idle=idle, extended=extended):
                        sdc = first
                        levels = {'top.u.phase': phase}
                        if idle is not None:
                            sdc += f'\nset_case_analysis {idle} [get_nets top.u.idle]'
                            levels['top.u.idle'] = idle
                        out = self.run_case(self.SPI, sdc, extended=extended)
                        self.assertEqual(out.get('clock_case_analysis'), levels)
                        muxes = [r['dest'] for r in out['crossings'] if r['rule'] == 'Ac_cdc05']
                        if idle is None:
                            self.assertCountEqual(muxes, ['top.u.p', 'top.u.q'])
                        else:
                            self.assertFalse(muxes)
                            self.assertEqual(self.data(out), [('same_source', 'CAUTION')])

    def test_internal_mode_scope_and_conflicts(self):
        rtl = self.SPI.replace('wire idle = b;', '''wire idle = b;
  wire [1:0] pair = {a,b};
  wire clash = a;
  assign clash = b;
  if (0) begin : off
    wire phase = a;
  end''')
        for target in ('phase', 'u/absent', 'u/off/phase', 'u/pair', 'u/pair[0]', 'u/q', 'u/a',
                       'u/clash', 'clk_a', 'u/ph*'):
            with self.subTest(target=target):
                out = self.run_case(rtl, f'set_case_analysis 1 [get_nets u/phase]\n'
                                         f'set_case_analysis 0 [get_nets {target}]')
                self.assertNotIn('clock_case_analysis', out)
                self.assertTrue(any('set_case_analysis' in c['rationale'] for c in out['crossings']))
        for text in ('set_case_analysis 0 [get_ports a]', 'set_case_analysis 0 [get_nets top.u.phase]'):
            out = self.run_case(self.SPI, 'set_case_analysis 1 [get_nets u/phase]\n' + text)
            self.assertNotIn('clock_case_analysis', out)
            self.assertTrue(any('conflict' in c['rationale'] for c in out['crossings']))

    def test_mode_must_agree_with_selected_driver_bit(self):
        rtl = """module route(input logic a, b, mode, output wire n);
  assign n = mode ? b : a;
endmodule
module top(input logic clk_a, clk_b, sel, d, output logic q);
  wire [1:0] tie = 2'b11;
  wire [1:0] cfg = {sel, sel};
  wire n;
  route u(clk_a, clk_b, CONTROL, n);
  logic p;
  always_ff @(posedge clk_a) p <= d;
  always_ff @(posedge n) q <= p;
endmodule"""
        for expr in ('tie[0]', '{sel}', 'cfg[1]', 'sel == 1', '&{sel, 1\'b1}', "sel + 1'b0"):
            for extended in (False, True):
                with self.subTest(expr=expr, extended=extended):
                    design = rtl.replace('CONTROL', expr)
                    parent = '' if expr == 'tie[0]' else 'set_case_analysis 1 [get_ports sel]\n'
                    wrong = self.run_case(design, parent + 'set_case_analysis 0 [get_pins u/mode]',
                                          extended=extended)
                    self.assertNotIn('clock_case_analysis', wrong)
                    self.assertEqual(self.data(wrong), [('asynchronous', 'VIOLATION')])
                    if extended:
                        self.assertTrue(any('conflict' in r['rationale'] for r in wrong['crossings']))
                    ok = self.run_case(design, parent + 'set_case_analysis 1 [get_pins u/mode]',
                                       extended=extended)
                    self.assertEqual(ok['clock_case_analysis']['top.u.mode'], 1)
                    self.assertEqual(self.data(ok), [('asynchronous', 'VIOLATION')])

    def test_joint_mode_conflict_on_distinct_internal_signals(self):
        rtl = self.SPI.replace('wire idle = b;', 'wire idle = ~a;')
        both = 'set_case_analysis 0 [get_nets u/phase]\nset_case_analysis 0 [get_nets u/idle]'
        out = self.run_case(rtl, both)
        self.assertNotIn('clock_case_analysis', out)
        self.assertTrue(any('conflict' in r['rationale'] for r in out['crossings']))
        ok = self.run_case(rtl, both.replace('0 [get_nets u/idle]', '1 [get_nets u/idle]'))
        self.assertEqual(ok['clock_case_analysis'], {'top.u.phase': 0, 'top.u.idle': 1})

    def test_inverted_clock_root_through_gate(self):
        rtl = """module prim_clock_gating(input logic clk_i, en_i, output logic clk_o);
 logic held;
 always_latch if (!clk_i) held <= en_i;
 assign clk_o = held & clk_i;
endmodule
module top(input logic clk_a, clk_b, en, d, sel, output logic q);
 wire n = ~clk_a;
 wire x = sel ? n : clk_b;
 wire g;
 prim_clock_gating u(x, en, g);
 logic src;
 always_ff @(posedge LAUNCH) src <= d;
 always_ff @(posedge g) q <= src;
endmodule"""
        mode = 'set_case_analysis 1 [get_ports sel]'
        for launch, sdc, common in (
            ('n', mode, True), ('clk_a', mode, True), ('clk_b', mode, False),
            ('n', '', False), ('n', 'set_case_analysis 0 [get_ports sel]', False),
            ('clk_a', mode + '\ncreate_clock -name G -period 20 [get_pins u/clk_i]', False),
            ('clk_a', mode + '\ncreate_clock -name G -period 20 [get_pins g]', False),
        ):
            with self.subTest(launch=launch, sdc=sdc):
                out = self.run_case(rtl.replace('LAUNCH', launch), sdc, extra=('--ignore-gated',))
                expected = ('divided', 'CAUTION') if common else ('asynchronous', 'VIOLATION')
                self.assertEqual(self.data(out), [expected])
                if 'get_pins g]' in sdc:
                    self.assertEqual(next(r['dest_root_domain'] for r in out['crossings']
                                          if r['rule'] == 'Ac_cdc01'), 'G')

    def test_multiple_drivers_stop_gate_root_and_gate_waiver(self):
        rtl = """module prim_clock_gating(input logic clk_i, en_i, output logic clk_o);
 logic held;
 always_latch if (!clk_i) held <= en_i;
 assign clk_o = held & clk_i;
endmodule
module top(input logic clk_a, clk_b, en, d, sel, output logic q);
 wire n = clk_a;
 DRIVER
 wire CLOCK;
 prim_clock_gating u(n, en, CLOCK);
 logic src;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge CLOCK) q <= src;
endmodule"""
        for name in ('g', 'gated_clk', 'n'):
            for driver in ('buf other(n, clk_b);', 'assign n = ~clk_b;',
                           'assign n = sel ? clk_b : ~clk_a;', 'assign n = ~clk_a;'):
                with self.subTest(name=name, driver=driver):
                    design = rtl.replace('DRIVER', driver)
                    if name == 'n':
                        design = design.replace('wire CLOCK;', '').replace('prim_clock_gating u(n, en, CLOCK);', '')
                    design = design.replace('CLOCK', name)
                    out = self.run_case(design, '', extra=('--ignore-gated',))
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    self.assertEqual(next(r['dest_root_domain'] for r in out['crossings']
                                          if r['rule'] == 'Ac_cdc01'), '')

    def test_primitive_monitor_does_not_drive_clock(self):
        rtl = """module top(input logic clk_a, d, output logic q, output wire tap);
 wire n = clk_a;
 buf monitor(tap, n);
 logic src;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge n) q <= src;
endmodule"""
        self.assertEqual(self.data(self.run_case(rtl, '')), [])

    def test_selected_clock_expression_preserves_polarity(self):
        rtl = """module top(input logic clk_a, clk_b, mode, sel, d, output logic q);
 wire [1:0] pair = {clk_a, ~clk_a};
 wire y = EXPR;
 logic src;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge y) q <= src;
endmodule"""
        async_clock = [('asynchronous', 'VIOLATION')]
        falling = [('same_source', 'CAUTION')]
        for expr, cases in (
            ('~(sel ? clk_a : clk_b)', (async_clock, falling)),
            ('(sel ? clk_a : clk_b) ^ mode', (async_clock, [])),
            ('sel ? (mode ? ~clk_a : clk_a) : clk_b', (async_clock, [])),
            ('$unsigned(sel) ? clk_a : clk_b', (async_clock, [])),
            ('pair[sel]', (falling, [])),
            ('pair[$unsigned(sel)]', (falling, [])),
            ('~pair[sel]', ([], falling)),
        ):
            for sel, expected in enumerate(cases):
                with self.subTest(expr=expr, sel=sel):
                    sdc = f'set_case_analysis {sel} [get_ports sel]\nset_case_analysis 0 [get_ports mode]'
                    out = self.run_case(rtl.replace('EXPR', expr), sdc)
                    self.assertEqual(self.data(out), expected)
                    self.assertFalse(any(r['rule'] == 'Ac_cdc05' for r in out['crossings']))

    def test_live_control_before_final_gate(self):
        rtl = """module top(input logic clk_a, clk_b, en, mode, dynamic_sel, d, output logic q);
 wire sel = SELECT;
 DRIVER
 logic held;
 always_latch if (!y) held <= en;
 wire g = held & y;
 always_ff @(posedge EVENT) q <= d;
endmodule"""
        for driver in (
            'wire y = mode ? (sel ? ~clk_a : clk_a) : clk_b;',
            'wire y = mode ? (sel ? clk_a : clk_b) : clk_b;',
            'wire y = {clk_a ^ sel};',
            'wire y = {1{clk_a ^ sel}};',
            'wire y = ^(~(sel ? clk_a : clk_b));',
            'wire y = +(clk_a ^ sel);',
            'logic x, y; always_comb begin x=d; y=clk_a ^ sel; end',
            'wire [1:0] pair = {clk_a, clk_a ^ sel}; wire y = pair[0];',
        ):
            for event in ('g', 'y'):
                for live in (True, False):
                    for extended in (True, False):
                        with self.subTest(driver=driver, event=event, live=live, extended=extended):
                            design = rtl.replace('SELECT', 'dynamic_sel' if live else "1'b0")
                            design = design.replace('DRIVER', driver).replace('EVENT', event)
                            out = self.run_case(design, 'set_case_analysis 1 [get_ports mode]', extended=extended)
                            self.assertEqual([(r['dest'], r['category']) for r in out['crossings']
                                              if r['rule'] == 'Ac_cdc05'],
                                             [('top.q', 'VIOLATION')] if live else [])

    def test_primitive_parity_clock(self):
        rtl = """module top(input logic clk_a, sel, mode, d, en, output logic q);
 wire y;
 OP u(y, clk_a, sel, mode);
 logic held;
 always_latch if (!y) held <= en;
 wire g = y & held;
 logic src;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge EVENT) q <= src;
endmodule"""
        for op in ('xor', 'xnor'):
            for event in ('y', 'g'):
                for extended in (False, True):
                    for sel in (None, 0, 1):
                        with self.subTest(op=op, event=event, extended=extended, sel=sel):
                            design = rtl.replace('OP', op).replace('EVENT', event)
                            sdc = 'set_case_analysis 0 [get_ports mode]'
                            if sel is not None:
                                sdc += f'\nset_case_analysis {sel} [get_ports sel]'
                            out = self.run_case(design, sdc, extended=extended)
                            self.assertEqual([r['dest'] for r in out['crossings'] if r['rule'] == 'Ac_cdc05'],
                                             ['top.q'] if sel is None else [])
                            if event == 'y' and sel is not None:
                                negative = bool(sel) != (op == 'xnor')
                                self.assertEqual(self.data(out), [('same_source', 'CAUTION')] if negative else [])

    def test_parity_gate_literals_require_a_known_level(self):
        rtl = """module top(input logic clk_a, d, output logic q);
 wire y;
 OP u(y, clk_a, FIXED);
 logic p;
 always_ff @(posedge clk_a) p <= d;
 always_ff @(posedge y) q <= p;
endmodule"""
        for op in ('xor', 'xnor'):
            for value in '01xz':
                with self.subTest(op=op, value=value):
                    design = rtl.replace('OP', op).replace('FIXED', f"1'b{value}")
                    out = self.run_case(design, 'create_clock -period 10 [get_ports clk_a]')
                    if value in 'xz':
                        self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                        self.assertFalse(any('dynamic_phase' in r for r in out['crossings']))
                    else:
                        inverted = (value == '1') != (op == 'xnor')
                        self.assertEqual(self.data(out), [('same_source', 'CAUTION')] if inverted else [])
                    self.assertEqual([r['dest'] for r in out['crossings'] if r['rule'] == 'Ac_cdc05'],
                                     ['top.q'] if value in 'xz' else [])

    def test_primitive_output_cannot_hide_an_impossible_mode(self):
        rtl = """module top(input logic clk_a, clk_b, sel, other, d, output logic q);
 DRIVER
 wire n = ctrl ? clk_b : clk_a;
 logic src;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge n) q <= src;
endmodule"""
        for driver in ("wire ctrl; buf b(ctrl, 1'b1);", 'wire ctrl = sel; buf b(ctrl, other);'):
            with self.subTest(driver=driver):
                out = self.run_case(rtl.replace('DRIVER', driver), 'set_case_analysis 0 [get_nets ctrl]')
                self.assertFalse(out.get('clock_case_analysis'))
                self.assertIn(('asynchronous', 'VIOLATION'), self.data(out))

    def test_clock_root_stops_at_overlapping_writes(self):
        rtl = """module top(input logic clk_a, clk_b, d, en, output logic q);
 DRIVER
 logic held, src;
 always_latch if (!n) held <= en;
 wire g = n & held;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge g) q <= src;
endmodule"""
        for driver, distinct in (
            ('wire b = clk_b; wire n = ~clk_a; alias n = b;', False),
            ('wire [0:0] p = ~clk_b; assign p[0] = ~clk_a; wire n = p[0];', False),
            ('wire [1:0] p; assign p[0] = ~clk_a; assign p[1:0] = {clk_b, clk_b}; wire n = p[0];', False),
            ('wire [1:0] p; assign p[0] = ~clk_a; assign p[1] = clk_b; wire n = p[0];', True),
        ):
            with self.subTest(driver=driver):
                out = self.run_case(rtl.replace('DRIVER', driver), '')
                expected = ('divided', 'CAUTION') if distinct else ('asynchronous', 'VIOLATION')
                self.assertEqual(self.data(out), [expected])

    def test_supply_and_split_write_do_not_accept_impossible_mode(self):
        rtl = """module top(input logic clk_a, clk_b, sel, d, output logic q);
 DRIVER
 wire n = ctrl ? clk_b : clk_a;
 logic src;
 always_ff @(posedge clk_a) src <= d;
 always_ff @(posedge n) q <= src;
endmodule"""
        for driver in ('supply1 ctrl;', "wire ctrl = ~sel; assign {ctrl} = 1'b1;"):
            with self.subTest(driver=driver):
                out = self.run_case(rtl.replace('DRIVER', driver), 'set_case_analysis 0 [get_nets ctrl]')
                self.assertFalse(out.get('clock_case_analysis'))
                self.assertIn(('asynchronous', 'VIOLATION'), self.data(out))

    def test_dynamic_phase_is_evidence_only(self):
        for combined, extended in ((False, False), (False, True), (True, True)):
            for mode in ('', 'set_case_analysis 0 [get_ports a]'):
                with self.subTest(combined=combined, extended=extended, mode=mode):
                    out = self.run_case(self.SPI, mode, combined=combined, extended=extended)
                    data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    self.assertEqual(data['severity'], 'high')
                    self.assertCountEqual([r['dest'] for r in out['crossings'] if r['rule'] == 'Ac_cdc05'],
                                          ['top.u.p', 'top.u.q'])
                    self.assertEqual(out['summary']['violations'], 3)
                    self.assertIn('dynamic_phase', data.get('timing_review', []))
                    self.assertEqual(data['dynamic_phase']['root'], 'top.clk_a')
                    self.assertTrue(data['dynamic_phase']['source_select'])
                    self.assertTrue(data['dynamic_phase']['dest_select'])
                    self.assertIn('phase selection', data['rationale'])
                    self.assertTrue(all('dynamic_phase' not in r for r in out['crossings'] if r != data))

    def test_phase_controls_follow_registers_through_aliases_and_mode_pins(self):
        rtl = self.SPI.replace('spi u(clk_a, a, b, d, q);', """
  logic [1:0] cfg;
  always_ff @(posedge config_clk) cfg <= {a, b};
  spi u(clk_a, cfg[1], cfg[0], d, q);""").replace('logic clk_a, a', 'logic clk_a, config_clk, a')
        for mode, indices in (('', [0, 1]), ('set_case_analysis 0 [get_nets u/idle]', [1]),
                              ('set_case_analysis 1 [get_pins u/a]', [0])):
            with self.subTest(mode=mode):
                out = self.run_case(rtl, mode)
                row, = (r for r in out['crossings'] if r['source'] == 'top.u.p' and r['dest'] == 'top.u.q')
                phase = row['dynamic_phase']
                expected = [{'signal': f'top.cfg[{i}]', 'kind': 'register', 'clock_root': 'top.config_clk'}
                            for i in indices]
                self.assertEqual(phase['source_controls'], expected)
                self.assertEqual(phase['dest_controls'], expected)
                self.assertIn(expected[0]['signal'], row['rationale'])
                self.assertEqual((row['category'], phase['steady_edges']), ('VIOLATION', 'opposite_edge'))

    def test_phase_controls_exclude_cancelled_bits_and_respect_local_pin_scope(self):
        rtl = """module branch(input logic clk, s, t, output logic y);
 wire sel = (s & t) | (s & ~t);
 assign y = sel ? ~clk : clk;
endmodule
module top(input logic clk_a, s, t, en, d, output logic q);
 wire x, y;
 branch u(clk_a, s ^ en, t, x);
 branch v(clk_a, s, en, y);
 logic p;
 always_ff @(posedge x) p <= d;
 always_ff @(posedge y) q <= p;
endmodule"""
        for mode, source in (('', ['en', 's']), ('set_case_analysis 0 [get_pins u/s]', [])):
            with self.subTest(mode=mode):
                out = self.run_case(rtl, mode)
                row, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                phase = row['dynamic_phase']
                self.assertEqual(phase['source_select'], bool(source))
                self.assertEqual(phase.get('source_controls', []),
                                 [{'signal': 'top.' + x, 'kind': 'input'} for x in source])
                self.assertEqual(phase['dest_controls'], [{'signal': 'top.s', 'kind': 'input'}])

    def test_dynamic_phase_requires_complementary_routes_to_one_input(self):
        rtl = """module top(input logic ref_i, alt, sel, mode, en, d, output logic q);
 wire neg = ~ref_i;
 wire mix = mode ? ~ref_i : ref_i;
 wire y = EXPR;
 logic p;
 always_ff @(posedge ref_i) p <= d;
 always_ff @(posedge y) q <= p;
endmodule"""
        for expr, common in (
            ('sel ? neg : ref_i', True),
            ('sel ? mix : ~mix', True),
            ('sel ? ref_i : ~alt', False),
            ('sel ? ~alt : alt', False),
            ('sel ? (ref_i & en) : ~ref_i', False),
            ('sel ? ref_i : ref_i', False),
            ('ref_i ^ alt', False),
        ):
            with self.subTest(expr=expr):
                out = self.run_case(rtl.replace('EXPR', expr), '', extra=('--ignore-gated',))
                data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertEqual('dynamic_phase' in data, common)
                if common:
                    self.assertEqual(data['dynamic_phase']['root'], 'top.ref_i')
                    self.assertFalse(data['dynamic_phase']['source_select'])
                    self.assertTrue(data['dynamic_phase']['dest_select'])
        for mode in ('set_case_analysis 1 [get_ports sel]', 'create_clock -period 10 -name Y [get_pins y]'):
            out = self.run_case(rtl.replace('EXPR', 'sel ? neg : ref_i'), mode)
            self.assertFalse(any('dynamic_phase' in r for r in out['crossings']))

    def test_declared_clock_parity_matches_mux_without_joining_domains(self):
        rtl = """module top(input logic ref_i, cfg, d, output logic q);
 wire launch = cfg ? ~ref_i : ref_i;
 wire capture;
 DRIVER
 logic p;
 always_ff @(posedge launch) p <= d;
 always_ff @(EDGE capture) q <= p;
endmodule"""
        sdc = 'create_clock -period 10 [get_ports ref_i]'
        for driver, inv in (
            ('assign capture = ref_i ^ cfg;', False),
            ('assign capture = cfg ~^ ref_i;', True),
            ('assign capture = ~(cfg ^ ref_i);', True),
            ('assign capture = ~ref_i ^ cfg;', True),
            ("wire inv = ref_i ^ 1'b1; assign capture = inv ~^ cfg;", False),
            ('xor u(capture, cfg, ref_i);', False),
            ("xnor u(capture, ref_i, cfg, 1'b1);", False),
        ):
            for edge in ('posedge', 'negedge'):
                with self.subTest(driver=driver, edge=edge):
                    out = self.run_case(rtl.replace('DRIVER', driver).replace('EDGE', edge), sdc)
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    row, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                    phase = row['dynamic_phase']
                    self.assertEqual(phase['root'], 'top.ref_i')
                    self.assertEqual(phase['dest_controls'], [{'signal': 'top.cfg', 'kind': 'input'}])
                    self.assertEqual(phase['source_controls'], phase['dest_controls'])
                    self.assertEqual(phase['steady_edges'],
                                     'opposite_edge' if inv != (edge == 'negedge') else 'same_edge')

    def test_parity_follows_clock_and_selector_across_instance_pins(self):
        rtl = """module rotate(input logic c, mode, output logic y);
 wire ref_pin = c;
 assign y = ref_pin ^ mode;
endmodule
module top(input logic clk_a, clk_b, cfg, d, output logic q);
 wire y;
 rotate u(clk_a, SELECT, y);
 logic p;
 always_ff @(posedge clk_a) p <= d;
 always_ff @(posedge y) q <= p;
endmodule"""
        sdc = 'create_clock -period 10 [get_ports clk_a]\ncreate_clock -period 13 [get_ports clk_b]'
        for select in ('cfg', 'clk_b'):
            with self.subTest(select=select):
                out = self.run_case(rtl.replace('SELECT', select), sdc)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                row, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual('dynamic_phase' in row, select == 'cfg')
                if select == 'cfg':
                    self.assertEqual(row['dynamic_phase']['root'], 'top.clk_a')
                    self.assertEqual(row['dynamic_phase']['dest_controls'],
                                     [{'signal': 'top.cfg', 'kind': 'input'}])

    def test_parity_requires_one_declared_clock_and_an_independent_selector(self):
        rtl = """module top(input logic ref_i, other, cfg, d, output logic q);
 wire y;
 DRIVER
 logic p;
 always_ff @(posedge ref_i) p <= d;
 always_ff @(posedge y) q <= p;
endmodule"""
        ref = 'create_clock -period 10 [get_ports ref_i]'
        both = ref + '\ncreate_clock -period 13 [get_ports other]'
        for driver, clocks, valid in (
            ('assign y = ref_i ^ cfg;', '', False),
            ('assign y = ref_i ^ other;', both, False),
            ('assign y = ref_i ^ (cfg & other);', both, False),
            ('assign y = ref_i ^ (cfg & ref_i);', ref, False),
            ('logic f; wire inv = ~other; always_ff @(posedge inv) f <= d; assign y = ref_i ^ other;', ref, False),
            ('xor u(y, other, ref_i);', both, False),
            ('xor u(y, cfg, ref_i, other);', both, False),
            ('assign y = ref_i ^ (cfg & d);', both, True),
            ('assign y = ref_i ^ cfg ^ d;', both, True),
            ('assign y = ref_i & cfg;', both, False),
        ):
            with self.subTest(driver=driver, clocks=clocks):
                out = self.run_case(rtl.replace('DRIVER', driver), clocks)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                row, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual('dynamic_phase' in row, valid)
                if valid:
                    self.assertEqual(row['dynamic_phase']['steady_edges'], 'unresolved')
                    self.assertEqual([c['signal'] for c in row['dynamic_phase']['dest_controls']],
                                     ['top.cfg', 'top.d'])

    def test_phase_selector_must_be_separate_from_clock_inputs(self):
        rtl = """module top(input logic clk_a, clk_b, input logic [3:0] mode, input logic d, output logic q);
 wire ref_n = ~clk_a;
 wire select = TEST;
 wire y = select ? clk_a : ref_n;
 logic p;
 always_ff @(posedge ref_n) p <= d;
 always_ff @(negedge y) q <= p;
endmodule"""
        sdc = 'create_clock -name B -period 20 [get_ports clk_b]'
        for expr, valid in (('mode == 4\'b1010', True), ('mode[0]', True), ('clk_a', False),
                            ('~clk_b', False), ('mode[0] & clk_b', False), ('mode[0] ^ clk_a', False)):
            with self.subTest(expr=expr):
                out = self.run_case(rtl.replace('TEST', expr), sdc)
                data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual('dynamic_phase' in data, valid)
                if valid:
                    self.assertEqual(data['dynamic_phase']['root'], 'top.clk_a')

    def test_phase_controls_exclude_the_source_of_another_clock_alias(self):
        rtl = """module top(input logic ref_i, other, cfg, d, output logic q, f);
 wire sig = ALIAS;
 wire launch = other ? ref_i : ~ref_i;
 wire capture = other ? ~ref_i : ref_i;
 logic p;
 always_ff @(posedge sig) f <= d;
 always_ff @(posedge launch) p <= d;
 always_ff @(posedge capture) q <= p;
endmodule"""
        for alias in ('other', '~other', 'cfg'):
            with self.subTest(alias=alias):
                out = self.run_case(rtl.replace('ALIAS', alias), 'create_clock -period 10 [get_ports ref_i]')
                row, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual((row['relationship'], row['category']), ('asynchronous', 'VIOLATION'))
                self.assertEqual('dynamic_phase' in row, alias == 'cfg')

    def test_dynamic_phase_through_latched_gate(self):
        rtl = """module top(input logic clk_a, clk_b, mode, sel, d, en, output logic q);
 wire x = sel ? ~clk_a : clk_a;
 wire branch = mode ? clk_b : x;
 logic held, p;
 always_latch if (!branch) held <= en;
 wire g = branch & held;
 always_ff @(posedge clk_a) p <= d;
 always_ff @(posedge g) q <= p;
endmodule"""
        mode = 'set_case_analysis 0 [get_ports mode]'
        for design, sdc, evidence in (
            (rtl, mode, True),
            (rtl, '', False),
            (rtl, 'set_case_analysis 1 [get_ports mode]', False),
            (rtl.replace('branch & held', 'branch & en'), mode, False),
            (rtl.replace('if (!branch)', 'if (branch)'), mode, False),
            (rtl, mode + '\ncreate_clock -name LOCAL -period 30 [get_pins g]', False),
        ):
            for extended in (False, True):
                with self.subTest(design=design, mode=sdc, extended=extended):
                    out = self.run_case(design, sdc, extended=extended, extra=('--ignore-gated',))
                    data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    self.assertEqual('dynamic_phase' in data, evidence)
                    if evidence:
                        self.assertEqual(data['dynamic_phase']['root'], 'top.clk_a')
                        self.assertTrue(data['dynamic_phase']['dest_select'])
                        self.assertFalse(data['dynamic_phase']['source_select'])

    def test_only_live_data_can_select_a_dynamic_phase(self):
        rtl = """module top(input logic clk_a, clk_b, s, t, d, output logic q);
 DRIVER
 wire y = sel ? ~stage : stage;
 logic p;
 always_ff @(posedge clk_a) p <= d;
 always_ff @(posedge y) q <= p;
endmodule"""
        sdc = 'create_clock -name B -period 10 [get_ports clk_b]'
        for driver, valid in (
            ('wire sel = s ^ t;', True),
            ('logic sel; always_ff @(posedge clk_b) sel <= s;', True),
            ('wire [1:0] bus = t ? {clk_b,s} : {s,s}; wire sel = bus[0];', True),
            ('wire [1:0] bus = t ? {clk_b,s} : {s,s}; wire sel = bus[1];', False),
            ('function automatic logic f(input logic a); return clk_b ^ a; endfunction wire sel = f(s);', False),
            ('wire sel; assign sel = ~sel;', False),
            ('wire sel;', False),
            ('wire sel = s && !s;', False),
            ('wire sel = s; wire stage = s ? ~clk_a : clk_a;', False),
            ('wire sel = ~s; wire stage = s ? ~clk_a : clk_a;', False),
        ):
            with self.subTest(driver=driver):
                if 'wire stage' not in driver:
                    driver += ' wire stage = clk_a;'
                out = self.run_case(rtl.replace('DRIVER', driver), sdc)
                data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual((data['relationship'], data['category']), ('asynchronous', 'VIOLATION'))
                self.assertEqual('dynamic_phase' in data, valid)

    def test_nominal_edges_include_event_polarity_and_selector_identity(self):
        rtl = """module top(input logic clk_a, s, t, d, output logic q);
 wire alias_s = s;
 wire launch = s ? ~clk_a : clk_a;
 wire capture = EXPR;
 logic p;
 always_ff @(posedge launch) p <= d;
 always_ff @(EDGE capture) q <= p;
endmodule"""
        for expr, event, expected in (
            ('alias_s ? ~clk_a : clk_a', 'posedge', 'same_edge'),
            ('alias_s ? ~clk_a : clk_a', 'negedge', 'opposite_edge'),
            ('alias_s ? clk_a : ~clk_a', 'posedge', 'opposite_edge'),
            ('alias_s ? clk_a : ~clk_a', 'negedge', 'same_edge'),
            ('!s ? ~clk_a : clk_a', 'negedge', 'same_edge'),
            ('t ? ~clk_a : clk_a', 'posedge', 'unresolved'),
            ('clk_a', 'negedge', 'unresolved'),
        ):
            with self.subTest(expr=expr, event=event):
                out = self.run_case(rtl.replace('EXPR', expr).replace('EDGE', event), '')
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual(data['dynamic_phase'].get('steady_edges'), expected)

    def test_nominal_edges_compare_boolean_functions_not_only_graph_nodes(self):
        rtl = """module top(input logic clk_a, a, b, c, d, output logic q);
 wire launch = (a ^ b) ? ~clk_a : clk_a;
 wire capture = EXPR ? ~clk_a : clk_a;
 logic p;
 always_ff @(posedge launch) p <= d;
 always_ff @(EDGE capture) q <= p;
endmodule"""
        for expr, expected in (
            ('((a & ~b) | (~a & b))', 'same_edge'),
            ('((a & b) | (~a & ~b))', 'opposite_edge'),
            ('(a ? !b : b)', 'same_edge'),
            ('(a & b)', 'unresolved'),
            ('(a ^ c)', 'unresolved'),
        ):
            for edge in ('posedge', 'negedge'):
                with self.subTest(expr=expr, edge=edge):
                    out = self.run_case(rtl.replace('EXPR', expr).replace('EDGE', edge), '')
                    data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                    self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                    flip = {'same_edge': 'opposite_edge', 'opposite_edge': 'same_edge', 'unresolved': 'unresolved'}
                    self.assertEqual(data['dynamic_phase']['steady_edges'],
                                     expected if edge == 'posedge' else flip[expected])

    def test_all_two_input_phase_functions_in_one_design(self):
        # Use disjoint encodings of each nonconstant truth table. The XOR
        # of the two masks gives the expected relationship in all four modes.
        lines = ['module top(input logic clk_a, a, b, d);']
        masks = range(1, 15)
        for m in masks:
            terms = [('a' if i & 2 else '~a') + ' & ' + ('b' if i & 1 else '~b')
                     for i in range(4) if m & (1 << i)]
            bits = [f"1'b{(m >> i) & 1}" for i in range(4)]
            mux = f'a ? (b ? {bits[3]} : {bits[2]}) : (b ? {bits[1]} : {bits[0]})'
            lines.extend([f"wire x{m} = ({' | '.join(terms)}) ? ~clk_a : clk_a;",
                          f'wire y{m} = ({mux}) ? ~clk_a : clk_a;',
                          f'logic p{m}; always_ff @(posedge x{m}) p{m} <= d;'])
        expected = {}
        for m in masks:
            for n in masks:
                for edge, flip in (('posedge', 0), ('negedge', 15)):
                    q = f'q_{m}_{n}_{edge}'
                    lines.append(f'logic {q}; always_ff @({edge} y{n}) {q} <= p{m};')
                    delta = m ^ n ^ flip
                    expected[f'top.{q}'] = {0: 'same_edge', 15: 'opposite_edge'}.get(delta, 'unresolved')
        out = self.run_case('\n'.join([*lines, 'endmodule']), '', extended=False)
        rows = [r for r in out['crossings'] if r['rule'] == 'Ac_cdc01']
        self.assertEqual(len(rows), len(expected))
        for row in rows:
            self.assertEqual(row['category'], 'VIOLATION')
            self.assertEqual(row['dynamic_phase']['steady_edges'], expected.pop(row['dest']), row['dest'])

    def test_phase_reconvergence_requires_a_common_root_on_every_arm(self):
        rtl = """module top(input logic clk_a, clk_b, s, t, en, d, output logic q);
 wire left = s ? ~clk_a : clk_a;
 wire right = t ? clk_a : ~clk_a;
 wire capture = EXPR;
 logic p;
 always_ff @(posedge clk_a) p <= d;
 always_ff @(posedge capture) q <= p;
endmodule"""
        for expr, expected in (
            ('en ? left : right', True),
            ('s ? (t ? ~clk_a : clk_a) : (en ? clk_a : ~clk_a)', True),
            ('~(en ? left : right)', True),
            ('en ? left : clk_a', True),
            ('s ? left : ~clk_a', False),
            ('en ? left : (t ? clk_b : ~clk_a)', False),
            ('en ? left : (clk_b ? clk_a : ~clk_a)', False),
            ('en ? left : (clk_a & t)', False),
        ):
            with self.subTest(expr=expr):
                out = self.run_case(rtl.replace('EXPR', expr), 'create_clock -period 10 [get_ports clk_b]')
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                data, = (r for r in out['crossings'] if r['rule'] == 'Ac_cdc01')
                self.assertEqual('dynamic_phase' in data, expected)
                if expected:
                    names = ['en', 's'] if expr == 'en ? left : clk_a' else ['en', 's', 't']
                    controls = [{'signal': 'top.' + n, 'kind': 'input'} for n in names]
                    self.assertEqual(data['dynamic_phase'], {
                        'root': 'top.clk_a', 'source_select': False, 'dest_select': True,
                        'steady_edges': 'unresolved', 'dest_controls': controls,
                    })

    def test_generated_scope_mux_through_alias(self):
        rtl = """module top(input logic clk_a, clk_b, sel, d, output logic q, r);
  if (1) begin : g
    wire z = sel ? clk_a : clk_b;
    wire y = z;
    always_ff @(posedge y) q <= d;
  end
  wire y = clk_a;
  always_ff @(posedge y) r <= d;
endmodule"""
        out = self.run_case(rtl, '', extended=False)
        self.assertEqual([(c['source'], c['dest']) for c in out['crossings'] if c['rule'] == 'Ac_cdc05'],
                         [('top.g.y', 'top.g.q')])

    def test_mux_clock_and_unnamed_async_guard(self):
        rtl = """module top(input logic clk_a, clk_b, sel, halt, d, output logic q);
  wire y = sel ? clk_a : clk_b;
  always_ff @(EVENTS) if (halt) q <= 0; else q <= d;
endmodule"""
        for events in ('negedge y or posedge halt', 'posedge halt or posedge y'):
            for extended in (False, True):
                with self.subTest(events=events, extended=extended):
                    out = self.run_case(rtl.replace('EVENTS', events), '', extended=extended)
                    self.assertEqual([(c['source'], c['dest']) for c in out['crossings']
                                      if c['rule'] == 'Ac_cdc05'], [('top.y', 'top.q')])

    def test_clock_mux_and_gate_tied_to_pass(self):
        for expr in ("clk_a & 1'b1", 'mode ? clk_a : aclk', '1 ? clk_a : aclk', 'clk_a | ~mode'):
            for extended in (False, True):
                with self.subTest(expr=expr, extended=extended):
                    rtl = TWO.replace('logic s;', f"wire mode = 1'b1; wire gated_clk = {expr}; logic s;")
                    rtl = rtl.replace('posedge aclk', 'posedge gated_clk')
                    out = self.run_case(rtl, 'create_clock -period 10 [get_ports clk_a]', extended=extended)
                    self.assertFalse([r for r in out['crossings'] if r['rule'] in ('Ac_cdc01', 'Ac_cdc05')])
                    other = self.run_case(rtl.replace("wire mode = 1'b1;", 'wire mode = d;')
                                          .replace(expr, 'mode ? clk_a : aclk'), '', extended=extended)
                    self.assertIn('Ac_cdc05', [c['rule'] for c in other['crossings']])

    def test_folded_clock_source_at_top(self):
        for name, sdc in (("aclk", ""), ("clk_a", "create_clock -name S -period 10 [get_ports top.clk_a]")):
            with self.subTest(name=name):
                rtl = TWO.replace("logic s;", f"logic s; wire gated_clk = {name} & 1'b1;")
                rtl = rtl.replace("posedge aclk", "posedge gated_clk").replace("posedge clk_a", f"posedge {name}")
                self.assertEqual(self.data(self.run_case(rtl, sdc)), [])

    def test_shared_internal_clock_through_wrappers(self):
        rtl = """module ff(input logic clk_i, d, output logic q);
  always_ff @(posedge clk_i) q <= d;
endmodule
module wrap(input logic clk_i, d, output logic q);
  if (1) begin : g
    ff inner(clk_i, d, q);
  end
endmodule
module top(input logic clk_a, clk_b, en, d, output logic q);
  wire branch = en ? clk_a : clk_b;
  wire copy = branch;
  logic s;
  wrap u(ORIGIN, d, s);
  ff v(branch, s, q);
endmodule"""
        for origin in ('branch', 'copy', 'clk_a'):
            for reverse in (False, True):
                with self.subTest(origin=origin, reverse=reverse):
                    body = rtl.replace('ORIGIN', origin)
                    if reverse:
                        body = body.replace('  ff v(branch, s, q);', '').replace(
                            'logic s;', 'logic s; ff v(branch, s, q);')
                    result = self.run_case(body, '')
                    self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')] if origin == 'clk_a' else [])
                    self.assertIn('Ac_cdc05', [c['rule'] for c in result['crossings']])
        declared = 'create_clock -name separate -period 10 [get_pins u/clk_i]'
        result = self.run_case(rtl.replace('ORIGIN', 'branch'), declared)
        self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])

    def test_sgdc_scoped_child_pin(self):
        rtl = """module child(input logic clk_i, d, output logic q);
  always_ff @(posedge clk_i) q <= d;
endmodule
module top(input logic clk_a, b, d, output logic q);
  logic s;
  always_ff @(posedge clk_a) s <= d;
  child u(b, s, q);
endmodule"""
        for pin in ('top.u.clk_i', 'u/clk_i'):
            with self.subTest(pin=pin):
                result = self.run_case(rtl, SGDC.replace('aclk', pin), sgdc=True)
                self.assertEqual(self.data(result), [])
                self.assertEqual({c['signal'] for c in result['structural']['clocks'] if c['flops']},
                                 {'clk_a', 'u.clk_i'})

    def test_sgdc_sync_clock_does_not_override_propagated_clocks(self):
        pair = 'sync_clock -name top/clk_a -domain D\nsync_clock -domain D -name aclk\n'
        clocks = 'clock -name clk_a -tag A -period 10\nclock -name aclk -tag B -period 10\n'
        for combined in (False, True):
            self.run_case(TWO, pair, sgdc=True, combined=combined, invalid=True)
            for text in (clocks + pair, pair + clocks, SGDC.replace('aclk -domain D', 'aclk -domain B') + pair):
                out = self.run_case(TWO, text, sgdc=True, combined=combined)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertTrue(any(r['rule'] == 'Setup_constraint' and 'sync_clock' in r['rationale']
                                    for r in out['crossings']))
            self.assertEqual(self.data(self.run_case(TWO, SGDC + pair, sgdc=True, combined=combined)), [])
        for bad in ('-name clk_a', '-domain D', '-name clk_a -domain D -tag T',
                    '-name clk_a -domain D -period 10', '-name * -domain D'):
            self.run_case(TWO, SGDC + 'sync_clock ' + bad, sgdc=True, invalid=True)

    def test_sgdc_sync_cell_applies_only_to_named_clock_pairs(self):
        rtl = """module trusted(input logic clk, d, output logic q);
always_ff @(posedge clk) q <= d;
endmodule
module top(input logic a, b, c, d, output logic q, r, s);
logic x, y;
always_ff @(posedge a) x <= d;
always_ff @(posedge c) y <= d;
trusted ab(b, x, q);
trusted cb(b, y, r);
trusted ac(c, x, s);
endmodule"""
        clocks = """clock -name a -domain A -period 10 -tag SRC
clock -name b -domain B -period 20
clock -name c -domain C -period 30
"""
        for filters, matched in (('-from_clk top.a -to_clk top/b', {'ab'}),
                                 ('-to_domain B -from_domain A', {'ab'}),
                                 ('-from_period 10 -to_period 20', {'ab'}),
                                 ('-to_clk b', {'ab', 'cb'}), ('-to_domain A', set()),
                                 ('', {'ab', 'cb', 'ac'})):
            with self.subTest(filters=filters):
                text = clocks + 'sync_cell -name unused trusted ' + filters
                out = self.run_case(rtl, text, sgdc=True)
                rows = {r['dest'].split('.')[1]: r for r in out['crossings'] if r['rule'] == 'Ac_cdc01'}
                self.assertEqual(set(rows), {'ab', 'cb', 'ac'})
                self.assertEqual({k for k, r in rows.items() if r.get('sync_type') == 'sync_cell'}, matched)
                self.assertEqual({k for k, r in rows.items() if r['category'] == 'VIOLATION'}, rows.keys() - matched)
                for k in matched:
                    self.assertIn('SGDC', rows[k]['rationale'])
                self.assertTrue(any(r['rule'] == 'Setup_cell' and r['source'] == 'unused' for r in out['crossings']))
        # A built-in name must not widen the explicit filters.
        model = clocks + 'sync_cell -name sync_2ff -to_clk b -from_clk a\nsync_cell -name sync_2ff -to_clk c'
        out = self.run_case(rtl.replace('trusted', 'sync_2ff'), model, sgdc=True, combined=True)
        self.assertEqual([r['dest'] for r in out['crossings']
                          if r['rule'] == 'Ac_cdc01' and r['category'] == 'VIOLATION'], ['top.cb.q'])
        # A mux registration cannot widen a scoped synchronizer model.
        scoped = clocks + 'sync_cell -name sync_2ff -from_clk a -to_clk b'
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp, 'cells.yaml')
            config.write_text('glitch_free_mux_cells: [sync_2ff]\n')
            for args in (('--glitch-free-mux-cell', 'sync_2ff'), ('--cdc-config', str(config))):
                with self.subTest(extra=args):
                    out = self.run_case(rtl.replace('trusted', 'sync_2ff'), scoped, sgdc=True, extra=args)
                    rows = [r for r in out['crossings'] if r['rule'] == 'Ac_cdc01']
                    self.assertEqual({r['dest'] for r in rows if r['category'] == 'VIOLATION'},
                                     {'top.cb.q', 'top.ac.q'})
                    self.assertTrue(any(r['rule'] == 'Setup_cell' and r['category'] == 'CAUTION'
                                        for r in out['crossings']))
        for bad in ('-from_clk a', '-from_domain A -to_clk b', '-to_domain B -to_period 20', '-to_period nan',
                    '-to_clk b -to_clk c', '-to_clk', '-x 1', '-name trusted'):
            self.run_case(rtl, clocks + 'sync_cell -name trusted ' + bad, sgdc=True, invalid=True)

    def test_sgdc_sync_cell_does_not_replace_hold_or_direct_capture_review(self):
        rtl = """module sampler(input logic b, rst_n, en, d, output logic q);
always_ff @(posedge b or negedge rst_n) if (!rst_n) q<=0; else if (en) q<=d;
endmodule
module top(input logic a, b, rst_n, d, en, output logic q);
logic x;
always_ff @(posedge a or negedge rst_n) if (!rst_n) x<=0; else x<=d;
sampler u(b, rst_n, ENABLE, x, q);
endmodule"""
        clocks = 'clock -name a -domain A\nclock -name b -domain B\n'
        model = 'sync_cell -name sampler -from_clk a -to_clk b\n'
        for enable, args in (("1'b1", ()), ("en", ()), ("en", ("--sync-cell", "sampler"))):
            with self.subTest(enable=enable, extra=args):
                out = self.run_case(rtl.replace('ENABLE', enable), clocks + model,
                                    sgdc=True, extended=False, extra=args)
                row, = [r for r in out['crossings'] if r['source'] == 'top.x' and r['dest'] == 'top.u.q']
                self.assertIn('SGDC', row['rationale'])
                if enable == 'en':
                    self.assertEqual(row['category'], 'VIOLATION')
                    self.assertEqual(row['hold_check']['status'], 'violated')
                    self.assertTrue(row['hold_check']['trace'])
                else:
                    self.assertTrue(row['direct_capture'])
                    self.assertNotIn('hold_check', row)

    def test_sgdc_inventory_preserves_period_and_phase(self):
        # Do not round distinct receiving phases into the same waveform.
        sgdc = ('clock -name clk_a -domain D -period 1.234567 -edge {0.1234567 1.000001}\n'
                'clock -name aclk -domain D -period 1.234567 -edge {0.1234568 1.000001}\n')
        out = self.run_case(TWO, sgdc, sgdc=True)
        clocks = {c['signal']: c for c in out['structural']['clocks']}
        self.assertEqual(clocks['clk_a']['edges_ns'], [0.1234567, 1.000001])
        self.assertEqual(clocks['aclk']['edges_ns'], [0.1234568, 1.000001])
        self.assertEqual({c['period_ns'] for c in clocks.values()}, {1.234567})
        self.assertEqual({c['period_ns'] for c in out['domains']}, {1.234567})
        self.assertTrue(self.data(out))

    def test_sgdc_disabled_release_check_warns(self):
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'top.sv').write_text(TWO)
            Path(tmp, 'clocks.sgdc').write_text(
                SGDC + 'reset_synchronizer -name out_n -reset rst_n -clock clk_a -value 0\n')
            for command, prefix in (('cdc', '--'), ('all', '--cdc-')):
                with self.subTest(command=command):
                    result = subprocess.run([BIN, command, '--top', 'top', 'top.sv', '-o', 'out',
                                             prefix + 'sgdc', 'clocks.sgdc'], cwd=tmp, text=True,
                                            capture_output=True, check=False)
                    self.assertIn(result.returncode, range(255), result.stderr)
                    self.assertIn('reset_synchronizer', result.stderr)
                    self.assertIn('extended-checks', result.stderr)

    def test_sgdc_domain_requires_explicit_grouping(self):
        for combined in (True, False):
            for domain in ('D', 'OTHER', ''):
                with self.subTest(combined=combined, domain=domain):
                    text = SGDC.replace('aclk -domain D', 'aclk' + (' -domain ' + domain if domain else ''))
                    result = self.run_case(TWO, text, sgdc=True, combined=combined)
                    self.assertEqual(self.data(result), [] if domain == 'D' else [('asynchronous', 'VIOLATION')])
                    clocks = [c for c in result['structural']['clocks'] if c['flops']]
                    self.assertEqual(len(clocks), 2)
                    self.assertTrue(all(c['origin'] == 'sgdc' and c['period_ns'] == 10 for c in clocks))
                    self.assertEqual(next(c['domain'] for c in clocks if c['signal'] == 'clk_a'), 'D')

    def test_sgdc_boundaries_keep_physical_clocks_but_check_capture_domains(self):
        rtl = TWO.replace('logic s;', 'logic s, t; assign q = s ^ t;').replace('q <= s;', 't <= d;')
        split = ['Port_input', 'Port_output', 'Port_unsync', 'Port_unsync']
        for other, rules in (('D -period 10', []), ('D -period 20', split), ('OTHER -period 10', split)):
            with self.subTest(other=other):
                text = SGDC.replace('aclk -domain D -period 10', 'aclk -domain ' + other)
                out = self.run_case(rtl, text, sgdc=True)
                self.assertEqual(sorted(c['rule'] for c in out['crossings'] if c['rule'].startswith('Port_')), rules)
                self.assertCountEqual([(c['dest'], c['category']) for c in out['crossings']
                                       if c['rule'] == 'Port_unsync'],
                                      [('top.s', 'VIOLATION'), ('top.t', 'VIOLATION')] if rules else [])
                ports = {p['port']: p['domains'] for p in out['structural']['ports']}
                self.assertEqual(ports['top.d'], ['aclk', 'clk_a'])
                self.assertEqual(ports['top.q'], ['aclk', 'clk_a'])

    def test_sgdc_port_clocks_check_both_directions_without_internal_crossings(self):
        for combined in (True, False):
            result = self.run_case(PORT_RTL, PORT_CLOCKS + PORT_IO, sgdc=True, combined=combined)
            self.assertEqual([(c['rule'], c['source'], c['dest'], c['source_domain'], c['dest_domain'])
                              for c in sorted(result['crossings'], key=lambda c: c['rule'])
                              if c['category'] == 'VIOLATION'], [
                                  ('Port_output', 'top.t', 'top.q', 'aclk', 'clk_a'),
                                  ('Port_unsync', 'top.d', 'top.t', 'clk_a', 'aclk')])
            self.assertFalse([c for c in result['crossings'] if c['rule'].startswith('Setup_')])
            ports = {p['port']: p['domains'] for p in result['structural']['ports']}
            self.assertEqual(ports['top.d'], ['aclk'])
            self.assertEqual(ports['top.q'], ['aclk'])
        for text in (PORT_CLOCKS, SGDC + PORT_IO, PORT_CLOCKS + PORT_IO.replace('clk_a', 'aclk')):
            self.assertEqual(self.run_case(PORT_RTL, text, sgdc=True)['crossings'], [])
        self.assertEqual(self.run_case(PORT_RTL, PORT_CLOCKS + PORT_IO, extended=False, sgdc=True)['crossings'], [])

    def test_sgdc_port_clocks_require_real_input_and_output_paths(self):
        for command in ('input -name gone -clock clk_a', 'output -name d -clock aclk',
                        'input -name q -clock aclk', 'input -name d -clock unknown',
                        'output -name q -clock D', 'output -name t -clock aclk'):
            with self.subTest(command=command):
                result = self.run_case(TWO, PORT_CLOCKS + command, sgdc=True)
                self.assertNotIn('sgdc_port_clocks', result)
                self.assertEqual(self.data(result), [('asynchronous', 'VIOLATION')])
                issue, = [c for c in result['crossings'] if c['rule'].startswith('Setup_')]
                self.assertEqual((issue['rule'], issue['source'], issue['dest']), ('Setup_port', 'SGDC', '4'))
                self.assertIn(command.split()[2], issue['rationale'])
        for command in ('input -name d', 'output -name q -clock *', 'input -name {d} -clock aclk',
                        'input -name d[0] -clock aclk', 'input -name d -name clk_a',
                        PORT_IO + '; input -name top.d -clock aclk', 'output -name q -clock aclk -sync'):
            with self.subTest(command=command):
                self.run_case(TWO, PORT_CLOCKS + command, sgdc=True, invalid=True)

    def test_sgdc_port_clock_uses_the_isolated_input_chain(self):
        rtl = PORT_RTL.replace('assign q = t;', 'always_ff @(posedge aclk) q <= t;')
        clocks = PORT_CLOCKS + 'input -name top.d -clock top.clk_a; output -name q -clock aclk'
        out = self.run_case(rtl, clocks, sgdc=True)
        self.assertEqual(out['sgdc_port_clocks'], {'top.d': 'clk_a', 'top.q': 'aclk'})
        self.assertNotIn('sgdc_port_clocks', self.run_case(rtl, clocks, sgdc=True, extended=False))
        stage, = [c for c in out['crossings'] if c['rule'] == 'Port_sync']
        self.assertEqual((stage['source_domain'], stage['dest_domain']), ('clk_a', 'aclk'))
        self.assertFalse([c for c in out['crossings'] if c['category'] != 'INFO'])
        for design in (rtl.replace('output logic q', 'output logic q, tap').replace(
                'endmodule', 'assign tap = t; endmodule'), PORT_RTL.replace('t <= d;', 'if (d) t <= ~t;')):
            out = self.run_case(design, clocks, sgdc=True)
            self.assertEqual([(c['source'], c['dest']) for c in out['crossings'] if c['rule'] == 'Port_unsync'],
                             [('top.d', 'top.t')])

    def test_sgdc_port_clocks_respect_related_periods_and_explicit_tag_pairs(self):
        skew = SGDC.replace('aclk -domain D -period 10', 'aclk -domain D -period 15')
        out = self.run_case(PORT_RTL, skew + PORT_IO, sgdc=True)
        self.assertCountEqual([(c['rule'], c['category']) for c in out['crossings']],
                              [('Port_input', 'CAUTION'), ('Port_output', 'CAUTION')])
        tags = SGDC.replace('clk_a ', 'clk_a -tag A ').replace('aclk ', 'aclk -tag B ')
        out = self.run_case(PORT_RTL, tags + 'sg_clock_group -group1 A -group2 B\n' + PORT_IO, sgdc=True)
        self.assertCountEqual([(c['source_domain'], c['dest_domain']) for c in out['crossings']
                               if c['category'] == 'VIOLATION'], [('A', 'B'), ('B', 'A')])

    def test_sgdc_port_clock_exception_checks_every_driver(self):
        rtl = PORT_RTL.replace('aclk, d', 'aclk, clk_c, d').replace('logic t;', 'logic t, s;')
        rtl = rtl.replace('assign q = t;', 'always_ff @(posedge clk_c) s <= d; assign q = s ^ t;')
        clocks = SGDC.replace('clk_a ', 'clk_a -tag A ').replace('aclk ', 'aclk -tag B ')
        clocks += 'clock -name clk_c -tag C -domain D -period 10\nsg_clock_group -group1 A -group2 B\n'
        out = self.run_case(rtl, clocks + PORT_IO, sgdc=True)
        self.assertCountEqual([(c['source'], c['dest']) for c in out['crossings'] if c['category'] == 'VIOLATION'],
                              [('top.d', 'top.t'), ('top.t', 'top.q')])

    def test_sgdc_port_clocks_reject_inferred_clocks_and_unobserved_ports(self):
        unused = PORT_RTL.replace('aclk, d', 'aclk, d, unused')
        text = 'clock -name aclk -period 10\ninput -name d -clock clk_a; input -name unused -clock aclk'
        out = self.run_case(unused, text, sgdc=True)
        self.assertCountEqual([(c['rule'], c['dest']) for c in out['crossings']],
                              [('Setup_port', '2'), ('Setup_port', '2')])
        self.assertEqual(len({c['id'] for c in out['crossings']}), 2)

    def test_sgdc_port_clocks_leave_shared_and_ff_checks_intact(self):
        rtl = TWO.replace('logic s;', 'logic s, t; assign q = s ^ t;').replace('q <= s;', 't <= d;')
        out = self.run_case(rtl, PORT_CLOCKS + PORT_IO, sgdc=True)
        self.assertCountEqual([c['rule'] for c in out['crossings']],
                              ['Port_input', 'Port_output', 'Port_unsync', 'Port_unsync'])
        text = PORT_CLOCKS + 'input -name d -clock aclk; output -name q -clock clk_a'
        out = self.run_case(TWO, text, sgdc=True)
        self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
        self.assertCountEqual([c['rule'] for c in out['crossings'] if c['category'] == 'VIOLATION'],
                              ['Ac_cdc01', 'Port_unsync', 'Port_output'])

    def test_sgdc_related_edges_and_periods_remain_visible(self):
        text = 'clock -name "clk_a" -domain D -period 10 -edge {"0" "5"}\n'
        for period, edges, expected in ((10, '0 5', []), (20, '0 10', [('same_source', 'CAUTION')]),
                                        (10, '2 7', [('same_source', 'CAUTION')])):
            with self.subTest(period=period, edges=edges):
                other = f'clock -name aclk -domain D -period {period} -edge {{{edges}}}'
                out = self.run_case(TWO, text + other, sgdc=True)
                self.assertEqual(self.data(out), expected)
                if period == 20:
                    self.assertIn('Ac_cdc08', out['crossings'][0]['recommendation'])
        other = SGDC.replace('aclk -domain D -period 10', 'aclk -domain D -period 15')
        self.assertEqual(self.data(self.run_case(TWO, other, sgdc=True)), [('same_source', 'CAUTION')])
        falling = TWO.replace('posedge aclk', 'negedge aclk')
        self.assertEqual(self.data(self.run_case(falling, SGDC, sgdc=True)), [('same_source', 'CAUTION')])

    def test_sgdc_async_tag_pair_overrides_domain(self):
        clocks = SGDC.replace('clk_a ', 'clk_a -tag T1 ').replace('aclk ', 'aclk -tag T2 ')
        for group in ('-group1 T1 -group2 T2', '-asynchronous -group2 {T1} -group1 T2'):
            with self.subTest(group=group):
                out = self.run_case(TWO, 'sg_clock_group ' + group + '\n' + clocks, sgdc=True)
                self.assertEqual(self.data(out), [('asynchronous', 'VIOLATION')])
                self.assertEqual({c['source']: c['signal'] for c in out['structural']['clocks'] if c['flops']},
                                 {'T1': 'clk_a', 'T2': 'aclk'})
        self.assertEqual(self.data(self.run_case(TWO, clocks, sgdc=True)), [])
        for group in ('-group1 T1 -group2 T1', '-group1 T1 -group2 T3', '-group1 T1',
                      '-group1 T2 -group1 T1', '-group1 T1 -group2 {T2 T1}'):
            self.run_case(TWO, clocks + 'sg_clock_group ' + group, sgdc=True, invalid=True)
        self.run_case(TWO, clocks.replace('T1', 'T2'), sgdc=True, invalid=True)

    def test_sgdc_tag_group_affects_only_the_named_pairs(self):
        rtl = """module top(input logic clk_a, aclk, clk_c, d, output logic q);
 logic s, t, u;
 always_ff @(posedge clk_a) s <= d;
 always_ff @(posedge aclk) t <= d;
 always_ff @(posedge clk_c) u <= d;
 assign q = s ^ t ^ u;
endmodule"""
        clocks = SGDC.replace('clk_a ', 'clk_a -tag T1 ').replace('aclk ', 'aclk -tag T2 ')
        clocks += 'clock -name clk_c -domain D -period 10 -tag T3\n'
        for group in ('-group1 {T1 T2} -group2 T3', '-group1 T1 -group2 T2',
                      '-group1 T1 -group2 T3', '-group1 T2 -group2 T3'):
            out = self.run_case(rtl, clocks + 'sg_clock_group ' + group, sgdc=True)
            self.assertEqual(sorted(c['rule'] for c in out['crossings'] if c['rule'] != 'Port_unsync'),
                             ['Port_input', 'Port_output'])
            self.assertCountEqual([(c['dest_domain'], c['category']) for c in out['crossings']
                                   if c['rule'] == 'Port_unsync'],
                                  [(tag, 'VIOLATION') for tag in ('T1', 'T2', 'T3') if tag in group])
        chain = rtl.replace('t <= d;', 't <= s;').replace('u <= d;', 'u <= t;')
        out = self.run_case(chain, clocks + 'sg_clock_group -group1 T1 -group2 T2', sgdc=True)
        self.assertEqual([(c['source'], c['dest']) for c in out['crossings'] if c['rule'] == 'Ac_cdc01'],
                         [('top.s', 'top.t')])

    def test_sgdc_rejects_bad_declarations(self):
        for text in ('', 'current_design other\nclock -name clk_a', 'clock -name aclk -period 0',
                     'clock -name aclk -domain', 'clock -name clk*', SGDC + 'clock -name top.aclk',
                     'clock -name clk_a -period 10 -edge {2 11}', 'clock -name aclk -edge {5 2}'):
            with self.subTest(text=text):
                self.run_case(TWO, text, sgdc=True, invalid=True)
        self.run_case(TWO, SGDC, sgdc=True, invalid=True, extra=('--sdc', 'constraints'))


if __name__ == '__main__':
    unittest.main()
