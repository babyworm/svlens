"""The conditional suite must keep its denominator, warning and lane scope."""

import unittest
from collections import Counter
from pathlib import Path

from hold_diff import compare
from hold_window import check_budget, check_labels, check_mode, reference


class Window(unittest.TestCase):
    def test_internal_controls_must_be_derived(self):
        profile = Path(__file__).with_name("cdc_audit") / "top-earlgrey-window.sgdc"
        levels = {line.split()[2]: line.split()[4] for line in profile.read_text().splitlines()
                  if line.startswith("set_case_analysis ")}
        fixed = levels.keys()
        self.assertEqual(len(fixed), 47)
        self.assertEqual(levels["u_rstmgr_aon.u_reg.cpu_info_ctrl_en_we"], "0")
        self.assertEqual(levels["u_dm_top.trst_n_muxed"], "0")
        for part in (2, 5):
            prefix = f"u_otp_ctrl.gen_partitions[{part}].gen_buffered.u_part_buf.state_raw_q"
            self.assertEqual({x: levels[x] for x in fixed if x.startswith(prefix)}, {prefix + "[4]": "0"})
        self.assertFalse(any(x.startswith("u_rom_ctrl.") for x in fixed))
        for bit in range(4):
            self.assertNotIn(f"u_flash_ctrl.u_flash_hw_if.rma_req[0][{bit}]", fixed)
        self.assertFalse(fixed & {
            "u_otp_ctrl.u_otp_ctrl_kdi.edn_ack_i",
            "u_dm_top.i_dm_csrs.dmi_req_valid_i", "u_rstmgr_aon.u_reg.reg_we",
            "u_pwrmgr_aon.low_power_hint", "u_rstmgr_aon.u_reg.u_cpu_info_ctrl_en.q",
            "u_usbdev.usbdev_impl.sof_valid", "u_usbdev.usbdev_impl.link_reset_o",
            "u_spi_device.u_memory_2p.u_mem.b_req_i", "u_usbdev.u_memory_2p.u_mem.b_req_i",
        })

    def test_missing_or_conflicting_operating_levels(self):
        profile = ["reset -name rst -value 0 -async", "set_case_analysis -name enable -value 1"]
        report = {"clock_case_analysis": {"top_earlgrey.enable": 1},
                  "sgdc_reset_declarations": {"top_earlgrey.rst": {"active": 0, "synchronous": False}}}
        self.assertFalse(check_mode(report, profile))
        self.assertTrue(check_mode({}, profile))
        self.assertTrue(check_mode(report, profile[:-1]))
        self.assertTrue(check_mode(report, [profile[0], profile[1].replace("value 1", "value 0")]))

    def test_default_must_close_the_same_rows_as_the_extended_run(self):
        closed = ("reset_invariant", "", "Ac_cdc01", "VIOLATION")
        limited = ("unproven", "reset", "Ac_cdc01", "VIOLATION")
        before = {("a", "b"): closed, ("c", "d"): limited}
        after = dict.fromkeys(before, closed)
        self.assertFalse(check_budget(compare(after, after)))
        for prior in (limited, ("unproven", "", "Ac_cdc01", "VIOLATION"),
                      ("stable", "", "Ac_cdc01", "INFO"),
                      ("reset_invariant", "", "Ac_cdc01", "INFO")):
            before["c", "d"] = prior
            self.assertTrue(check_budget(compare(before, after)))

    def test_inventory(self):
        labels = reference()
        self.assertEqual(len(labels), 46)
        self.assertEqual(Counter(row["expected"] for row in labels.values()), {
            "reset_invariant": 21, "source_invariant": 8, "completion_invariant": 1, "reset_masked": 10,
            "settled_invariant": 4, "lane_invariant": 2,
        })

    def test_completion_must_be_the_only_proof(self):
        key = ("top.tx", "top.rx")
        labels = {key: {"expected": "completion_invariant", "category": "VIOLATION", "bit": ""}}
        check = {"status": "proven", "completion_invariant": True, "source_invariant": False}
        row = {"source": key[0], "dest": key[1], "category": "VIOLATION", "hold_check": check}
        self.assertFalse(check_labels(labels, [row]))
        for flag in ("source_invariant", "settled_invariant", "reset_invariant", "reset_held",
                     "reset_masked", "receiver_invariant", "mode_masked", "invariant_bits"):
            with self.subTest(flag=flag):
                mixed = dict(row, hold_check={**check, flag: ["tx[3]"] if flag == "invariant_bits" else True})
                self.assertTrue(any(flag in error for error in check_labels(labels, [mixed])))
                # Completion can also be hidden by a higher-priority label outside the focused cases.
                self.assertTrue(check_labels({}, [mixed]))

    def test_omitted_duplicate_or_wrong_lane_fails(self):
        labels = {("top.tx", "top.rx"): {"expected": "lane_invariant", "category": "VIOLATION", "bit": "3"}}
        row = {"source": "top.tx", "dest": "top.rx", "category": "VIOLATION", "rule": "Ac_cdc01",
                   "hold_check": {"status": "proven", "invariant_bits": ["tx[3]"]}}
        self.assertFalse(check_labels(labels, [row]))
        for rows in ([], [row, row], [dict(row, category="INFO")],
                     [dict(row, hold_check={"status": "proven", "invariant_bits": ["tx[4]"]})],
                     [dict(row, hold_check={"status": "proven", "reset_invariant": True})]):
            with self.subTest(rows=rows):
                self.assertTrue(check_labels(labels, rows))
