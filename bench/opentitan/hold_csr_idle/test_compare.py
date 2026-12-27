"""Keep source retention, mode-specific path exclusion and missing checks separate."""

import unittest

if __package__:
    from . import compare
else:
    import compare


class CompareTest(unittest.TestCase):
    def test_one_source_multiple_destinations_and_unobserved_banks(self):
        labels = {"held": "held", "live": "open", "other": "held"}
        pairs = [self.pair("held", "x", "source_invariant"),
                 self.pair("held", "y", "source_invariant"),
                 self.pair("live", "x", "unproven")]
        counts, unseen = compare.check(labels, pairs)
        self.assertEqual(counts, {"held": 2, "open": 1})
        self.assertEqual(unseen, {"other"})

    def test_do_not_accept_false_holds_missing_or_excluded_paths(self):
        for label, after in (("open", "source_invariant"), ("held", "no_path"),
                             ("held", "unproven"), ("open", "missing")):
            with self.subTest(label=label, after=after), self.assertRaises(ValueError):
                compare.check({"a": label}, [self.pair("a", "b", after)])
        row = self.pair("a", "b", "source_invariant")
        with self.assertRaises(ValueError):
            compare.check({"a": "held"}, [row, row])
        with self.assertRaises(ValueError):
            compare.check({"a": "held"}, [dict(row, after_category="INFO")])

    @staticmethod
    def pair(source, dest, after):
        return {"source": source, "dest": dest, "before": "unproven", "after": after,
                "before_category": "VIOLATION", "after_category": "VIOLATION",
                "before_rule": "Ac_cdc01", "after_rule": "Ac_cdc01"}
