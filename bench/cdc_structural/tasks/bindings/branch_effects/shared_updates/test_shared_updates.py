"""Check the shared selector truth tables without external EDA tools."""

import csv
import unittest
from itertools import product
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from .designs import SharedUpdate, cases
else:
    from designs import SharedUpdate, cases


class SharedUpdateTests(unittest.TestCase):
    def test_labels_include_every_source_and_capture(self):
        suite = list(cases())
        self.assertEqual(len({case.name for case in suite}), 18)
        self.assertEqual(len({case.rtl for case in suite}), 18)
        with Path(__file__).with_name("labels.csv").open(newline="") as stream:
            labels = list(csv.reader(stream))[1:]
        self.assertEqual(len(labels), 216)
        self.assertEqual(labels, [list(row) for case in suite for row in case.labels])

    def test_binary_input_flips_match_the_roles(self):
        for case in cases():
            rows = {v: case.expected(*v) for v in product("01", repeat=6)}
            for i, src in enumerate(case.sources):
                for j, dst in enumerate(("q", "snapshot")):
                    live = any(bits[i] == "0" and output[j] != rows[bits[:i] + ("1",) + bits[i + 1:]][j]
                               for bits, output in rows.items())
                    self.assertEqual(live, case.pin_roles[dst][src] != "absent", (case.name, src, dst))

    def test_a_copy_observes_the_shared_bit_at_its_own_assignment(self):
        for site in ("inline", "task", "function"):
            for mode, outputs in (
                ("rise", ("00", "01")),
                ("copy_before", ("00", "00")),
                ("copy_after", ("00", "01")),
                ("overwrite", ("00", "00")),
            ):
                case = SharedUpdate(site, mode)
                self.assertEqual(tuple(case.expected(*v) for v in ("010001", "110001")), outputs)

    def test_unknown_conditions_and_indices_have_different_effects(self):
        for bit in "xz":
            case = SharedUpdate("task", "fall")
            self.assertEqual(case.expected(bit, "1", "0", "0", "1", "1"), "01")
            self.assertEqual(case.expected("0", "1", "0", "0", "1", bit), "00")


if __name__ == "__main__":
    unittest.main()
