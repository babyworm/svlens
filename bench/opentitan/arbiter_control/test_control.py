"""Check the independent pin inventory without an OpenTitan checkout."""

import unittest
from collections import Counter

if __package__:
    from .check_control import labels, priority, sockets
else:
    from check_control import labels, priority, sockets


class ControlLabels(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rows = list(labels())
        cls.index = {row[:5]: row[5:] for row in cls.rows}

    def test_inventory(self):
        self.assertEqual(len(self.rows), len(self.index))
        self.assertEqual(len({r.socket for r in self.rows}), 19)
        self.assertEqual(Counter(r.label for r in self.rows),
                         {"live": 6500, "inert": 41, "absent": 577})

    def test_prefix_and_mask_input_are_different(self):
        for socket, n in ((23, 3), (24, 2)):
            for i in range(n):
                self.assertEqual(self.index[socket, "mask_q", i, "prefix", n - 1], ("both", "inert"))
                self.assertEqual(self.index[socket, "request", i, "prefix", n - 1], ("both", "live"))
                self.assertEqual(self.index[socket, "mask_q", i, "mask_next", 0], ("none", "absent"))
            self.assertEqual(self.index[socket, "mask_q", 0, "mask_d", 0], ("both", "live"))

    def test_request_grant_influence_depends_on_the_cut(self):
        def count(ready, free_mask):
            total = 0
            for _, indices, _, _ in sockets():
                n = len(indices)
                for i in range(n):
                    changed = 0
                    for mask in range(1 << n if free_mask else 1):
                        for request in range(1 << n):
                            reference = priority(n, request, mask, ready)["grant"]
                            changed |= reference ^ priority(n, request ^ (1 << i), mask, ready)["grant"]
                    total += changed.bit_count()
            return total

        self.assertEqual(count(0, True), 0)
        self.assertEqual(count(1, False), 66)
        self.assertEqual(count(1, True), 91)

    def test_two_rows_have_independent_spare_pins(self):
        for i in (0, 1):
            for offset in (0, 106):
                self.assertEqual(self.index[24, "mask_q", i, "storage_d", offset], ("none", "absent"))
                self.assertEqual(self.index[24, "mask_q", i, "storage_d", offset + 1], ("control", "live"))
            self.assertEqual(self.index[24, "req_rptr", i, "mask_d", 0], ("control", "live"))
            self.assertEqual(self.index[24, "rsp_rptr", i, "mask_d", 0], ("none", "absent"))
        self.assertNotIn((23, "mask_q", 0, "storage_d", 0), self.index)


if __name__ == "__main__":
    unittest.main()
