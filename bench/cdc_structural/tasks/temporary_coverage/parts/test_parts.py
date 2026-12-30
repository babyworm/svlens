"""Guard partial-read histories and exact D pin labels."""

import csv
import shutil
import sys
import unittest
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.temporary_coverage import check_labels as oracle
from bench.cdc_structural.tasks.temporary_coverage.parts.designs import (
    FIELDS,
    Sample,
    cases,
)


class PartialReads(unittest.TestCase):
    def test_all_cases_have_independent_word_and_pin_labels(self):
        suite = list(cases())
        self.assertEqual(len({c.rtl for c in suite}), 12)
        self.assertEqual(sum(bool(c.required) for c in suite), 5)
        self.assertEqual(sum(len(sources) for c in suite for sources in c.pins.values()), 51)
        with Path(__file__).with_name("labels.csv").open(newline="") as stream:
            self.assertEqual(list(csv.reader(stream)), [list(FIELDS), *[list(c.label) for c in suite]])

    def test_binary_dependencies_cover_exactly_the_sampled_sources(self):
        for sample in cases():
            vectors = {v: sample.expected(*v) for v in product("01", repeat=4)}
            for j, receiver in enumerate(("q", "snapshot")):
                live = {name for i, name in enumerate(("a", "p", "t", "u"))
                        if any(v[i] == "0" and row[j] != vectors[v[:i] + ("1",) + v[i + 1:]][j]
                               for v, row in vectors.items())}
                self.assertEqual(live, set(sample.pins[receiver]), sample.name)

    def test_declared_index_changes_without_moving_the_high_lane(self):
        for direction, held in (("held", "a[2]"), ("reverse_held", "a[0]")):
            sample = Sample(direction)
            self.assertEqual(sample.held_bit, held)
            self.assertEqual(sample.drivers, ("u", "t", "p"))
        for current in product("01xz", repeat=3):
            self.assertEqual(Sample("split").expected("0", *current), Sample("reverse").expected("1", *current))

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"), "Requires Icarus")
    def test_moving_only_the_read_changes_the_required_storage(self):
        for left, right in (("split", "held"), ("reverse", "reverse_held"), ("concat", "held_concat")):
            covered, held = Sample(left), Sample(right)
            differences = [(a, b) for a, b in zip(covered.rtl.splitlines(), held.rtl.splitlines(), strict=True)
                           if a != b]
            self.assertEqual(len(differences), 1)
            self.assertTrue(all("q <=" in line for line in differences[0]))
            with self.subTest(pair=(left, right)), TemporaryDirectory() as tmp:
                cwd = Path(tmp)
                rows = oracle.HISTORIES
                (cwd / "binary.mem").write_text("\n".join(rows) + "\n")
                (cwd / "binary_tb.sv").write_text(oracle.stimulus(len(rows), "binary"))
                for sample, sensitivity in ((covered, 0), (held, 8)):
                    (cwd / f"{sample.name}.sv").write_text(sample.rtl)
                    changed = oracle.simulate(cwd, sample, sample.name, rows)
                    self.assertEqual(len(changed), sensitivity)


if __name__ == "__main__":
    unittest.main()
