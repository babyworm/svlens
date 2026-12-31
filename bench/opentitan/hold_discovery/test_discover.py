import unittest

if __package__:
    from . import discover
else:
    import discover


class FilterTest(unittest.TestCase):
    @unittest.skipUnless(discover.OT.is_dir(), "requires bench/opentitan/fetch.sh")
    def test_complete_bank(self):
        rows = discover.enumerate_paths()
        self.assertEqual(256, len({r["source"] for r in rows}))
        self.assertEqual(list(range(256)), [r["index"] for r in rows])
        self.assertEqual(
            rows[-1]["source"],
            "top_earlgrey.u_spi_device.u_reg.u_cmd_filter_7_filter_255.q",
        )
        self.assertEqual(rows[-1]["dest"], "top_earlgrey.u_spi_device.u_passthrough.cmd_filter")
        for r in rows:
            self.assertEqual((r["bank"], r["lane"]), divmod(r["index"], 32))
            self.assertEqual((r["prefix"], r["capture_bit"]), divmod(r["index"], 2))

    def test_missing_and_duplicate_pairs(self):
        rows = [{"source": s, "dest": "filter", "control_dest": "info"} for s in ("a", "b", "c")]
        path = {"source": "a", "dest": "filter", "hold_check": {"status": "unproven"}}
        other = {"source": "b", "dest": "info"}
        a, b, c = discover.compare(rows, {"crossings": [path, path, other]})
        self.assertEqual((a["matches"], a["control_matches"]), (2, 0))
        self.assertEqual((b["matches"], b["control_matches"]), (0, 1))
        self.assertEqual(c["matches"], 0)
        self.assertIsNone(c["control_matches"])
        self.assertEqual(b["hold_status"], "")

    def test_absent_receiver_cannot_pass_negative_control(self):
        rows = [{"source": "a", "dest": "filter", "control_dest": "info"}]
        crossing = {"source": "a", "dest": "filter"}
        (row,) = discover.compare(rows, {"crossings": [crossing]})
        self.assertEqual(row["matches"], 1)
        self.assertIsNone(row["control_matches"])


if __name__ == "__main__":
    unittest.main()
