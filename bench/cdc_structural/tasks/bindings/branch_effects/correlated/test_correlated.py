"""Guard both false positives and dropped crossings in the selector benchmark."""

import csv
import shutil
import sys
import unittest
from collections import Counter
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[6]))
from bench.cdc_structural.tasks.bindings.branch_effects import (
    check_index_mutations as mutations,
)
from bench.cdc_structural.tasks.bindings.branch_effects.correlated import (
    check_labels,
    designs,
    score,
)


class CorrelationTests(unittest.TestCase):
    def test_labels_cover_every_pair_once(self):
        cases = list(designs.cases())
        self.assertEqual(score.fixtures(), cases)
        self.assertEqual(len({c.name for c in cases}), 19)
        self.assertEqual(len({c.rtl for c in cases}), 19)
        rows = [row for c in cases for row in c.labels]
        with check_labels.LABELS.open(newline="") as stream:
            self.assertEqual(list(csv.reader(stream))[1:], [list(row) for row in rows])
        self.assertEqual(len({row[:3] for row in rows}), 228)
        self.assertEqual(Counter(row[5] for row in rows), Counter(data=51, control=30, absent=147))

    def test_binary_influence_matches_the_labels(self):
        for case in designs.cases():
            captures = {v: case.expected(*v) for v in product("01", repeat=6)}
            for i, src in enumerate(case.sources):
                for j, dst in enumerate(("q", "snapshot")):
                    active = any(v[i] == "0" and value[j] != captures[v[:i] + ("1",) + v[i + 1:]][j]
                                 for v, value in captures.items())
                    self.assertEqual(active, case.pin_roles[dst][src] != "absent", (case.name, src, dst))

    def test_opposite_arms_cannot_both_leave_the_initial_selector(self):
        for site in ("inline", "task", "function"):
            for lane, want in ((0, ("00", "00")), (1, ("01", "00")), (2, ("00", "01"))):
                sample = designs.Sample(site, f"onehot_{lane}")
                self.assertEqual(tuple(sample.expected(*v) for v in ("010000", "110000")), want)

    def test_unknown_guard_selects_else_and_unknown_index_keeps_u(self):
        case = designs.Sample("inline", "runtime")
        for p in "xz":
            self.assertEqual(case.expected(p, "1", "1", "0", "1", "0"), "01")
            self.assertEqual(case.expected("0", "1", "1", "0", "1", p), "00")

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("iverilog", "vvp", "yosys")),
                         "Requires Icarus and Yosys with Slang")
    def test_both_readers_reject_changed_store_reachability(self):
        for case, old, new in (
            (designs.Sample("inline", "closed_high"), "sel[0] = 1'b0;", "sel[0] = 1'b1;"),
            (designs.Sample("task", "onehot_1"), "update(p);", ""),
        ):
            with self.subTest(case=case.name), TemporaryDirectory() as tmp:
                cwd = Path(tmp)
                vectors = mutations.BINARY
                (cwd / "inputs.mem").write_text("\n".join(vectors) + "\n")
                (cwd / "tb.sv").write_text(mutations.testbench(len(case.sources), len(vectors), "inputs.mem"))
                before = mutations.simulate(cwd, "original", case.rtl)
                after = mutations.simulate(cwd, "mutant", mutations.edit(case.rtl, old, new))
                self.assertEqual(before, {v: case.expected(*v) for v in vectors})
                witness = next((v for v in vectors if before[v] != after[v]), None)
                self.assertIsNotNone(witness)
                for frontend in ("slang", "native"):
                    mutations.prove(cwd, case, witness, before[witness], after[witness], frontend)

    def test_score_counts_missing_and_extra_separately(self):
        sample = designs.Sample("task", "onehot_0")
        row = {
            "rule": "Ac_cdc01", "category": "VIOLATION", "severity": "high", "sync_type": "none",
            "source": "top.d", "dest": "top.snapshot",
        }
        network = SimpleNamespace(names=(), limited=False, pairs=lambda _: ())
        result = score.measure([sample], lambda rtl: ([row], network))
        self.assertEqual(result["alerts"]["fn"], 2)
        self.assertEqual(result["alerts"]["fp"], 1)
        self.assertEqual(result["alerts"]["tn"], 9)
        self.assertEqual(result["graph"]["fp"], 0)
        self.assertEqual(result["graph"]["fn"], 2)
        self.assertEqual(result["graph"]["tn"], 10)


if __name__ == "__main__":
    unittest.main()
