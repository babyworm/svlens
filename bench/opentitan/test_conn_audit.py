"""Guard the positional checks for the pinned Earlgrey connection report."""

import unittest

from conn_audit.check import check_lanes


def lane(source, dest, src_bit, dst_bit):
    return {"source": f"top_earlgrey.{source}", "dest": f"top_earlgrey.{dest}",
            "kind": "approximate", "source_bits": {"low": src_bit, "high": src_bit},
            "dest_bits": {"low": dst_bit, "high": dst_bit}}


def paths():
    alert = "u_uart0.gen_alert_tx[0].u_prim_alert_sender.u_prim_generic_flop"
    for bit in (0, 1):
        yield lane(alert + ".q_o[1:0]", alert + ".d_i[1:0]", 0, bit)
    for bit in range(6):
        output = ("sda_o", "scl_o")[bit % 2]
        yield lane(f"u_i2c{bit // 2}.i2c_core.{output}", "u_pinmux_aon.periph_to_mio_oe_i[71:0]", 0, 32 + bit)
    for group in reversed(range(25)):
        for bit in range(32):
            yield lane("u_keymgr.u_lfsr.state_o[63:0]", "u_keymgr.u_kmac_if.gen_data_i[799:0]",
                       bit, 32 * group + bit)


class LaneChecks(unittest.TestCase):
    def test_compacted_lanes_still_require_one_match_per_bit(self):
        rows = list(paths())
        compact = dict(rows[8], source_bits={"low": 0, "high": 31}, dest_bits={"low": 768, "high": 799})
        rest = rows[:8] + rows[40:]
        self.assertEqual(check_lanes(rest + [compact]), {"replicated": 800, "inverted": 8})
        for changes in ([compact, rows[15]], [dict(compact, dest_bits={"low": 767, "high": 798})],
                        [dict(compact, source_bits={"low": 31, "high": 0})]):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                check_lanes(rest + changes)

    def test_checked_rows_and_unrelated_paths(self):
        self.assertEqual(check_lanes([*paths(), lane("other.q", "other.d", 0, 0)]),
                         {"replicated": 800, "inverted": 8})

    def test_direct_missing_extra_and_moved_lanes_fail(self):
        rows = list(paths())
        for index in (1, 6, 9):
            row = rows[index]
            rest = rows[:index] + rows[index + 1:]
            for changed in ([], [row, row], [dict(row, kind="direct")],
                            [dict(row, dest_bits={"low": 0, "high": 1})],
                            [dict(row, source_bits={"low": 40, "high": 40})]):
                with self.subTest(index=index, changed=changed), self.assertRaises(ValueError):
                    check_lanes(rest + changed)
