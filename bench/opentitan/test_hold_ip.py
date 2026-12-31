"""Check that local IP evidence cannot replace the full-chip result."""

import unittest

from hold_ip import compare


def sample(src, dest, status):
    return {
        "source": src,
        "dest": dest,
        "source_file": "cell.sv",
        "dest_file": "dest.sv",
        "source_line": 8,
        "dest_line": 5,
        "hold_check": {
            "status": status,
            "trace": ["edge"] if status == "violated" else [],
        },
    }


class IPTest(unittest.TestCase):
    def test_stays_local_and_does_not_hide_absent_or_cross_ip_pairs(self):
        a = sample(
            "top_earlgrey.u_pwrmgr_aon.q", "top_earlgrey.u_pwrmgr_aon.d", "unproven"
        )
        b = dict(a, dest="top_earlgrey.u_pwrmgr_aon.d2")
        c = dict(a, dest="top_earlgrey.u_usbdev.d")
        hit = sample("pwrmgr.q", "pwrmgr.d", "violated")
        rows = list(compare([a, b, c], {"pwrmgr": [hit]}))
        self.assertEqual(
            [r["ip_result"] for r in rows], ["violated", "missing", "cross_ip"]
        )
        self.assertEqual([r["soc_result"] for r in rows], ["unproven"] * 3)
        self.assertEqual(rows[0]["trace_steps"], 1)

    def test_same_leaf_name_cannot_substitute_for_a_different_flop(self):
        a = sample(
            "top_earlgrey.u_pinmux_aon.q", "top_earlgrey.u_pinmux_aon.d", "unproven"
        )
        hit = sample("pinmux.q", "pinmux.d", "violated")
        for candidate, expected in (
            ([hit, hit], "ambiguous"),
            ([dict(hit, source_line=9)], "different_rtl"),
            ([dict(hit, hold_check=None)], "no_check"),
        ):
            (row,) = compare([a], {"pinmux": candidate})
            self.assertEqual(row["ip_result"], expected)
            self.assertEqual(row["parameters"], "overrides_unchecked")
