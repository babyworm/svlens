"""The inventory must count missing launch pairs even if no tool found them."""

import unittest

if __package__:
    from .slots import inventory, score
else:
    from slots import inventory, score


class Slots(unittest.TestCase):
    def setUp(self):
        self.nodes = {n: {"name": n} for _, a, b, _ in inventory() for n in (a, b)}
        self.edges = {(a, b): "traced" for _, a, b, yes in inventory() if yes}

    def test_each_slot_is_unique_and_has_no_self_edge(self):
        pairs = {(a, b) for _, a, b, _ in inventory() if a != b}
        self.assertEqual(len(pairs), 324)
        self.assertEqual(len(list(inventory())), len(pairs))
        results = score(self.nodes, self.edges)
        for group, pos, neg in (("usb", 12, 264), ("spi", 33, 15)):
            row = results[group]
            self.assertEqual((row["tp"], row["tn"], row["traced"]), (pos, neg, pos))
            self.assertFalse(row["discrepancies"])

    def test_absence_is_measured_from_the_rtl(self):
        for group, row in score(self.nodes, {}).items():
            self.assertEqual(row["fn"], {"usb": 12, "spi": 33}[group])
            self.assertFalse(row["tp"])

    def test_extra_edge_and_missing_route_are_separate(self):
        a, b = next(iter(self.edges))
        self.edges[a, b] = "missing"
        extra = next(
            (x, y) for group, x, y, yes in inventory() if group == "spi" and not yes
        )
        self.edges[extra] = "traced"
        rows = score(self.nodes, self.edges)
        self.assertEqual(rows["spi"]["fp"], 1)
        self.assertEqual(rows["usb"]["traced"], 11)
        self.assertEqual(len(rows["usb"]["discrepancies"]), 1)

    def test_ambiguous_pairs_or_absent_nodes_are_not_negatives(self):
        src, dst = next(iter(self.edges))
        self.edges[src, dst] = "duplicate"
        with self.assertRaisesRegex(ValueError, "Repeated pair"):
            score(self.nodes, self.edges)
        del self.nodes[src]
        with self.assertRaisesRegex(ValueError, "Missing"):
            score(self.nodes, {})


if __name__ == "__main__":
    unittest.main()
