import json
import tempfile
import unittest
from collections import Counter
from pathlib import Path

import audit


class Population(unittest.TestCase):
    def test_depth_two_feedback_is_a_real_control_dependency(self):
        hit, = [r for r in audit.read_table("sample.tsv")
                if r["source"].endswith("gen_combo_act[0].i_combo_act.i_cfg_ec_rst_pulse.sync_rptr.u_sync_2.q_o")
                and r["dest"].endswith("gen_combo_act[0].i_combo_act.cfg_ec_rst_timer")]
        self.assertEqual(hit["verdict"], "TP")
        self.assertIn("rvalid_o", hit["evidence"])

    def test_spi_output_enable_reaches_the_wake_filter(self):
        hit, = [r for r in audit.read_table("sample.tsv") if r["source"].endswith("gen_csb_gen[0].csb_q")
                and r["dest"].endswith("filter_activity.stored_value_q")]
        self.assertEqual(hit["verdict"], "REVIEW")
        self.assertIn("sd_en_o", hit["evidence"])

    def test_pinned_profiles_cannot_be_mixed(self):
        self.assertEqual(audit.population(2729, 1616, 520, 1477), "masked")
        self.assertEqual(audit.population(2735, 1616, 520, 1477), "folded")
        self.assertEqual(audit.reviewed_sample("folded"), audit.reviewed_sample("selects"))
        self.assertEqual(audit.population(2736, 1616, 521, 1477), "selects")
        self.assertEqual(audit.population(2854, 1614, 521, 1477), "lanes")
        self.assertEqual(audit.population(2860, 1614, 521, 1477), "current")
        self.assertEqual(audit.population(3078, 1614, 524, 1477), "before_projection")
        self.assertEqual(audit.population(3108, 1615, 540, 1477), "before_filter")
        self.assertEqual(audit.population(3132, 2187, 540, 2049), "original")
        for counts in ((2729, 1616, 521, 1477), (2729, 1614, 520, 1477),
                       (2735, 1616, 521, 1477), (2736, 1616, 520, 1477),
                       (2736, 1616, 524, 1477), (2736, 1614, 521, 1477), (2760, 1614, 521, 1477),
                       (2854, 1614, 524, 1477), (2860, 1614, 524, 1477), (3078, 1614, 521, 1477),
                       (3108, 1615, 540, 2049),
                       (3108, 1616, 540, 1477), (3108, 1615, 507, 1477)):
            with self.assertRaises(ValueError):
                audit.population(*counts)

    def test_alert_lane_change_retains_the_historical_sample(self):
        self.assertEqual(audit.reviewed_sample("lanes"), audit.reviewed_sample("current"))

    def test_masked_eop_replaces_one_reviewed_false_alarm(self):
        previous = audit.reviewed_sample("folded")
        current = audit.reviewed_sample("masked")
        self.assertEqual(current, audit.read_table("sample.tsv"))
        self.assertEqual(current, sorted(current, key=audit.rank))
        self.assertEqual(Counter(r["verdict"] for r in current), dict(REVIEW=74, UNKNOWN=17, FP=8, TP=1))
        pairs = set(map(audit.key, current))
        self.assertEqual(len(pairs), 100)
        removed, = [r for r in previous if audit.key(r) not in pairs]
        self.assertEqual([removed], audit.read_table("retired_masked.tsv"))
        self.assertTrue(removed["source"].endswith("u_phy_config_eop_single_bit.q"))
        self.assertTrue(removed["dest"].endswith("u_usb_fs_rx.token_payload_q"))
        self.assertEqual(removed["verdict"], "FP")
        self.assertEqual(current[:99], [r for r in previous if r != removed])
        self.assertIn(".u_rv_timer.", current[-1]["source"])
        self.assertTrue(current[-1]["dest"].endswith("gen_flash_cores[1].u_core.u_rd.gen_bufs[0].u_rd_buf.out_o.attr"))
        self.assertEqual(current[-1]["verdict"], "REVIEW")

    def test_constant_selects_replace_three_unresolved_routes(self):
        previous = audit.reviewed_sample("lanes")
        current = audit.reviewed_sample("selects")
        self.assertEqual(current, sorted(current, key=audit.rank))
        self.assertEqual(Counter(r["verdict"] for r in current), dict(REVIEW=73, UNKNOWN=17, FP=9, TP=1))
        pairs = set(map(audit.key, current))
        self.assertEqual(len(pairs), 100)
        removed = [r for r in previous if audit.key(r) not in pairs]
        self.assertEqual(removed, audit.read_table("retired_selects.tsv"))
        self.assertEqual([r["verdict"] for r in removed], ["UNKNOWN"] * 3)
        self.assertEqual(current[:97], [r for r in previous if r not in removed])
        self.assertEqual([r["verdict"] for r in current[97:]], ["FP", "REVIEW", "REVIEW"])

    def test_filter_changes_one_reviewed_sample_pair(self):
        original = audit.reviewed_sample("original")
        filtered = audit.reviewed_sample("before_projection")
        self.assertEqual(original, audit.reviewed_sample("before_filter"))
        for group in (original, filtered):
            self.assertEqual(len(set(map(audit.key, group))), 100)
            self.assertEqual(group, sorted(group, key=audit.rank))
        dropped, = set(map(audit.key, original)) - set(map(audit.key, filtered))
        self.assertTrue(dropped[1].endswith("u_usbdev_aon_wake.astate_q"))
        added, = set(map(audit.key, filtered)) - set(map(audit.key, original))
        self.assertTrue(added[0].endswith("u_core.fetch_enable_q"))

    def test_projection_replaces_six_unresolved_routes(self):
        previous = audit.reviewed_sample("before_projection")
        current = audit.reviewed_sample("current")
        self.assertEqual(current, sorted(current, key=audit.rank))
        self.assertEqual(Counter(r["verdict"] for r in current), dict(REVIEW=71, UNKNOWN=20, FP=8, TP=1))
        pairs = set(map(audit.key, current))
        self.assertEqual(len(pairs), 100)
        removed = [r for r in previous if audit.key(r) not in pairs]
        self.assertEqual(removed, audit.read_table("retired_projection.tsv"))
        self.assertEqual([r["verdict"] for r in removed], ["UNKNOWN"] * 6)
        self.assertEqual(current[:94], [r for r in previous if r not in removed])
        self.assertEqual([r["dest"] for r in current[94:] if r["verdict"] == "UNKNOWN"],
                         ["top_earlgrey.u_flash_ctrl.u_flash_ctrl_prog.cnt"])

    def test_duplicate_pairs_cannot_replace_distinct_crossings(self):
        row = dict(source="a", dest="b", category="VIOLATION")
        with self.assertRaises(ValueError):
            audit.index([row, row], "VIOLATION", 2)


class TimingReview(unittest.TestCase):
    def setUp(self):
        self.row = dict(id="CAUTION-1", category="CAUTION", source="a", dest="b", source_domain="src",
                        dest_domain="dst", relationship="divided", rule="Ac_cdc01",
                        sdc_multicycle_setup_cycles=None, sdc_multicycle_hold_cycles=None,
                        sdc_multicycle_start_referenced=False, sdc_multicycle_ambiguous=False,
                        sdc_false_path=False)
        self.header = "source_domain\tdest_domain\toffset_ps\treason\n"

    def phases(self, body, rows=None):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "phases.tsv"
            path.write_text(self.header + body)
            return audit.read_phases(path, rows or [self.row])

    def test_offset(self):
        for delta in ("0", "-90", "+50"):
            result = audit.timing(self.row, self.phases(f"src\tdst\t{delta}\tfunctional\n"))
            self.assertEqual(result["offset_ps"], int(delta))
            self.assertIn("declared phase", result["review"])
            self.assertEqual(result["id"], "CAUTION-1")

    def test_reject_bad_input(self):
        for body in ("dst\tsrc\t0\twrong direction", "src\tdst\t1.5\tfraction",
                     "src\tdst\t0\t ", "src\tdst\t0\ta\nsrc\tdst\t0\tb"):
            with self.subTest(body=body), self.assertRaises(ValueError):
                self.phases(body)

    def test_exception_review(self):
        phases = self.phases("src\tdst\t0\tfunctional")
        for setup, hold, ambiguous, expected in [
                (2, None, False, "unpaired"), (None, 1, False, "unpaired"),
                (2, 1, False, "scope"), (None, None, True, "conflicting")]:
            row = dict(self.row, sdc_multicycle_setup_cycles=setup, sdc_multicycle_hold_cycles=hold,
                       sdc_multicycle_ambiguous=ambiguous)
            self.assertIn(expected, audit.timing(row, phases)["review"])

    def native(self):
        phase = dict(id="CLK-1", source_domain="src", dest_domain="dst",
                     source_edge="negedge", dest_edge="posedge", offset_ps=0,
                     owner="STA", date="2026-12-21", reason="test mode")
        return dict(self.row, source_edge="negedge", dest_edge="posedge", clock_phase=phase)

    def test_native_phase_and_exception_edges(self):
        row = dict(self.native(), sdc_multicycle_setup_cycles=2, sdc_multicycle_hold_cycles=1,
                   sdc_multicycle_setup_reference="start", sdc_multicycle_hold_reference="end",
                   timing_review=["check setup", "check hold"])
        reverse = dict(self.row, source_domain="dst", dest_domain="src",
                       source_edge="posedge", dest_edge="negedge")
        phases = audit.read_phases(None, [row, dict(row, id="CAUTION-2"), reverse])
        result = audit.timing(row, phases)
        self.assertEqual((result["offset_ps"], result["phase_reason"]), (0, "test mode"))
        self.assertEqual((result["phase_id"], result["phase_owner"], result["phase_date"]),
                         ("CLK-1", "STA", "2026-12-21"))
        self.assertEqual((result["source_edge"], result["dest_edge"]), ("negedge", "posedge"))
        self.assertEqual((result["setup_reference"], result["hold_reference"]), ("start", "end"))
        self.assertIn("check hold", result["timing_review"])
        self.assertIn("scope", result["review"])
        self.assertIsNone(audit.timing(reverse, phases)["offset_ps"])

    def test_separate_edges_and_legacy_tsv(self):
        native = self.native()
        other = dict(native, source_edge="posedge", clock_phase=None, sdc_multicycle_setup_cycles=3,
                     sdc_multicycle_setup_reference="unspecified", sdc_multicycle_hold_reference=None)
        phases = audit.read_phases(None, [native, other])
        result = audit.timing(other, phases)
        self.assertIsNone(result["offset_ps"])
        self.assertEqual(result["setup_reference"], "unspecified")
        self.assertIsNone(result["hold_reference"])
        self.assertIn("unpaired", result["review"])
        legacy = self.phases("src\tdst\t-10\tmode A", [other])
        self.assertEqual(audit.timing(other, legacy)["offset_ps"], -10)

    def test_no_ambiguous_or_conflicting_offsets(self):
        native = self.native()
        phase = native["clock_phase"]
        assert isinstance(phase, dict)
        opposite = dict(self.row, source_edge="posedge", dest_edge="posedge")
        for rows in ([native], [opposite, dict(opposite, source_edge="negedge")]):
            with self.assertRaises(ValueError):
                self.phases("src\tdst\t0\tsame", rows)
        for changes in (dict(dest_edge="negedge"), dict(offset_ps=2), dict(id="CLK-2")):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                audit.read_phases(None, [native, dict(native, clock_phase=dict(phase, **changes))])
        with self.assertRaises(ValueError):
            audit.read_phases(None, [native, dict(native, clock_phase=None)])
        with self.assertRaises(ValueError):
            audit.read_phases(None, [native, dict(opposite, clock_phase=dict(phase, source_edge="posedge"))])

    def test_templates_group_by_directed_edges(self):
        a = dict(self.row, source_edge="posedge", dest_edge="posedge")
        b = dict(a, dest_edge="negedge")
        c = dict(a, source_domain="dst", dest_domain="src")
        rows = [a, c, b, b, self.native()]
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            audit.clock_templates(out, rows)
            text = (out / "clock-phases.yaml.txt").read_text()
            self.assertTrue(all(line.startswith("#") for line in text.splitlines()))
            self.assertEqual(text.count("kind: divided-clock"), 3)
            self.assertLess(text.index('dest_edge: "negedge"'), text.index('dest_edge: "posedge"'))
            self.assertIn("CLK-1", text)
            self.assertNotIn("offset_ps: 0", text)
            audit.clock_templates(out, [self.row])
            legacy = (out / "clock-phases.yaml.txt").read_text()
            self.assertNotIn("posedge", legacy)
            self.assertNotIn("negedge", legacy)

    def load(self, report):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "report.json"
            path.write_text(json.dumps(report))
            return audit.load(path)

    def test_schema_requires_edges_and_exact_pair_totals(self):
        row = self.native()
        rows = [row, dict(row, source="a2"), dict(row, source="a3", category="INFO")]
        pair = dict(source_domain="src", dest_domain="dst", source_edge="negedge",
                    dest_edge="posedge", cautions=2, phase_id="CLK-1")
        report = dict(version="1.6", crossings=rows, divided_clock_pairs=[pair])
        for version in ("1.6", "1.7", "1.8"):
            self.assertEqual(self.load(dict(report, version=version)), rows[:2])
        for pairs in (None, [], [pair, pair], [dict(pair, cautions=1)], [dict(pair, phase_id=None)],
                      [dict(pair, dest_edge="negedge")], [pair, dict(pair, source_domain="other")]):
            with self.subTest(pairs=pairs), self.assertRaises(ValueError):
                self.load(dict(report, divided_clock_pairs=pairs))
        for version in ("1.4", "1.5"):
            self.assertEqual(self.load(dict(version=version, crossings=[self.row])), [self.row])
        with self.assertRaises(ValueError):
            self.load(dict(report, version="unknown"))
        for edge in ("", None, "rising"):
            invalid = dict(self.row, source_edge=edge, dest_edge="posedge")
            invalid_pair = dict(pair, source_edge=edge, cautions=1, phase_id=None)
            with self.subTest(edge=edge), self.assertRaises(ValueError):
                self.load(dict(report, crossings=[invalid], divided_clock_pairs=[invalid_pair]))
        with self.assertRaises(ValueError):
            self.load(dict(report, crossings=[self.row], divided_clock_pairs=[]))
        plain = dict(report, crossings=[dict(row, clock_phase=None)],
                     divided_clock_pairs=[dict(pair, cautions=1, phase_id=None)])
        self.assertEqual(len(self.load(plain)), 1)
        missing_id = dict(pair, cautions=1)
        del missing_id["phase_id"]
        with self.assertRaises(ValueError):
            self.load(dict(plain, divided_clock_pairs=[missing_id]))

    def test_divided_reports_must_agree_before_offsets(self):
        row = self.native()
        phase = row["clock_phase"]
        assert isinstance(phase, dict)
        before = [row, dict(row, source="a2")]
        after = [dict(before[1], id="CAUTION-8"), row]
        self.assertEqual(audit.checked_divided(before, after), before)
        for change in (dict(dest="c"), dict(relationship="asynchronous"), dict(rule="Ac_cdc03"),
                       dict(dest_edge="negedge"), dict(source_domain="another"), dict(clock_phase=None),
                       dict(clock_phase=dict(phase, offset_ps=-50)), dict(clock_phase=dict(phase, reason="other"))):
            with self.subTest(change=change), self.assertRaises(ValueError):
                audit.checked_divided(before, [after[0], dict(row, **change)])


if __name__ == "__main__":
    unittest.main()
