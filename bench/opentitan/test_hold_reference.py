"""Checks for the independently enumerated full-chip endpoint population."""

import unittest

from hold_reference import edge_proof, observe, observe_edges, reference


class ReferenceTest(unittest.TestCase):
    def test_one_edge_labels_do_not_turn_an_omission_into_an_exclusion(self):
        proof = {
            ("ibex", "a", "b"): "blocked",
            ("ibex", "a", "c"): "open",
            ("ibex", "a", "d"): "absent",
        }
        rows = list(observe_edges(proof, []))
        self.assertEqual([r["result"] for r in rows], ["miss", "miss", "unknown"])
        crossing = {
            "source": "a",
            "dest": "b",
            "category": "INFO",
            "rule": "Ac_cdc01",
            "sync_type": "none",
            "hold_check": {"status": "proven"},
        }
        rows = list(observe_edges(proof, [crossing]))
        self.assertEqual((rows[0]["proof"], rows[0]["result"]), ("blocked", "excluded"))
        rows = list(observe_edges(proof, [crossing, crossing]))
        self.assertEqual(rows[0]["result"], "ambiguous")

    def test_guard_labels_require_controls_and_consistent_support(self):
        word = {
            "width": "10",
            "edge_diff": "unsat",
            "advance": "sat",
            "clear": "sat",
            "bypass": "sat",
        }
        self.assertEqual(edge_proof("word", word), "blocked")
        for field in word:
            with self.subTest(field=field), self.assertRaises(ValueError):
                edge_proof("word", {**word, field: "unknown"})
        for group in ("usb_tx", "keymgr"):
            with self.subTest(group=group), self.assertRaises(ValueError):
                edge_proof(group, {"proof": "absent", "structural": "True"})
        with self.assertRaises(ValueError):
            edge_proof("usb_se0", {"proof": "blocked", "structural": "True"})

    def test_coherent_no_path_is_unsafe_under_a_split(self):
        label = edge_proof(
            "usb_se0", {"proof": "split_sensitive", "structural": "True"}
        )
        labels = {("usb_se0", "a", "b"): label}
        bad = {
            "source": "a",
            "dest": "b",
            "category": "INFO",
            "rule": "Ac_cdc01",
            "sync_type": "none",
            "hold_check": {"status": "proven"},
        }
        for report, expected in (
            ([], "miss"),
            ([bad], "false_exclusion"),
            ([bad, bad], "ambiguous"),
            ([{**bad, "hold_check": {"status": "unproven"}}], "hit"),
        ):
            with self.subTest(expected=expected):
                (row,) = observe_edges(labels, report)
                self.assertEqual(row["result"], expected)

    def test_flash_labels_require_both_phases_and_each_positive_control(self):
        row = {
            "phase0_diff": "unsat",
            "phase1_diff": "unsat",
            "early_diff_0": "sat",
            "early_diff_1": "sat",
            "load_change_0": "sat",
            "load_change_1": "sat",
            "width": "128",
        }
        self.assertEqual(edge_proof("fifo", row), "blocked")
        for field in row:
            with self.subTest(field=field), self.assertRaises(ValueError):
                edge_proof("fifo", dict(row, **{field: ""}))

    def test_absent_pair_is_a_miss_even_when_both_endpoints_vanish(self):
        inputs = [("pwm", {"source": "a", "dest": "b"})]
        (row,) = observe(reference(inputs), [])
        self.assertEqual(row["result"], "miss")

    def test_gateway_uses_its_clock_net_even_without_reported_endpoints(self):
        routes = [
            ("gateway", {"source": "q", "dest": dst, "same_clock_net": same})
            for dst, same in (("active", "True"), ("pending", "False"))
        ]
        rows = list(observe(reference(routes), []))
        self.assertEqual([r["result"] for r in rows], ["same_net", "miss"])

    def test_disjoint_control_requires_endpoint_coverage(self):
        inputs = [("spi", {"source": "a", "dest": "b", "control_dest": "c"})]
        paths = [{"source": "a", "dest": "b"}]
        ref = reference(inputs)
        self.assertEqual([r["result"] for r in observe(ref, paths)], ["hit", "unknown"])
        paths.append({"source": "z", "dest": "c"})
        self.assertEqual([r["result"] for r in observe(ref, paths)], ["hit", "absent"])
        paths.append({"source": "a", "dest": "c"})
        self.assertEqual([r["result"] for r in observe(ref, paths)], ["hit", "extra"])

    def test_bit_lanes_collapse_but_hold_and_direct_stay_separate(self):
        inputs = [
            (
                "plic",
                {
                    "source": "x",
                    "dest": "q",
                    "same_clock_net": "False",
                    "source_bit": i,
                },
            )
            for i in (0, 1)
        ]
        inputs.append(("plic", {"source": "z", "dest": "q", "same_clock_net": "True"}))
        crossing = {
            "source": "x",
            "dest": "q",
            "direct_capture": True,
            "hold_check": {"status": "unproven"},
        }
        a, b = observe(reference(inputs), [crossing])
        self.assertEqual(
            (a["result"], a["direct_capture"], a["hold"]), ("hit", True, "unproven")
        )
        self.assertEqual(b["result"], "same_net")

    def test_a_proven_exclusion_is_not_a_hit_on_a_live_path(self):
        inputs = [("pwm", {"source": "a", "dest": "b"})]
        no_path = {
            "source": "a",
            "dest": "b",
            "category": "INFO",
            "rule": "Ac_cdc01",
            "sync_type": "none",
            "hold_check": {"status": "proven"},
        }
        (row,) = observe(reference(inputs), [no_path])
        self.assertEqual(row["result"], "excluded")
        (row,) = observe(reference(inputs), [no_path, {"source": "a", "dest": "b"}])
        self.assertEqual(row["result"], "ambiguous")

    def test_truncating_the_reference_cannot_improve_recall(self):
        from hold_reference import check_population

        with self.assertRaisesRegex(ValueError, "population"):
            check_population(reference([("pwm", {"source": "a", "dest": "b"})]))


if __name__ == "__main__":
    unittest.main()
