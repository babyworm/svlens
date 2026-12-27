"""Falsification controls for the shared DM and Flash reset experiment."""

import unittest

from hold_diff import compare
from hold_release import DM, PROFILE, check_changes, released_profile


class ResetHistory(unittest.TestCase):
    def test_only_change_the_shared_reset_assumption(self):
        base = PROFILE.read_text()
        released = released_profile(base)
        self.assertEqual(released.count("set_case_analysis "), 57)
        self.assertIn("reset -name u_dm_top.i_dm_csrs.rst_ni -value 0 -async", released)
        self.assertNotIn("u_flash_ctrl.rst_ni", released)
        self.assertNotIn("u_flash_eflash.rst_ni", released)
        for pin in ("u_flash_ctrl.rst_ni", "u_dm_top.trst_n_muxed"):
            with self.assertRaises(ValueError):
                released_profile(base.replace(pin, "unrelated"))

    def test_only_credit_dm_with_its_original_caution(self):
        caution = ("Ac_cdc04", "CAUTION")
        opened = ("unproven", "reset", *caution)
        closed = ("reset_invariant", "", *caution)
        other = ("other", "reader")
        before = {DM: opened, other: opened}
        after = {DM: closed, other: opened}
        self.assertFalse(check_changes(compare(before, after)))
        for changed in (before, {other: closed, DM: opened}, {other: closed, DM: closed},
                        {**after, DM: ("reset_invariant", "", "Ac_cdc04", "INFO")},
                        {**after, DM: ("no_path", "", *caution)}, {DM: closed}):
            self.assertTrue(check_changes(compare(before, changed)))
