"""Protect final writes, forwarded reads and four-state branch semantics."""

import json
import shutil
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[5]))
from bench.cdc_structural.tasks.temporary_coverage.final_value import (
    check_labels as oracle,
)
from bench.cdc_structural.tasks.temporary_coverage.final_value.designs import (
    LABELS,
    Sample,
    cases,
)


class FinalValue(unittest.TestCase):
    def test_binary_support_of_each_lane_matches_the_csv(self):
        suite = list(cases())
        self.assertEqual(list(LABELS), [c.name for c in suite])
        self.assertEqual(len({c.rtl for c in suite}), 10)
        self.assertEqual(sum(len(pins) for c in suite for pins in c.pins.values()), 39)
        for c in suite:
            rows = {v: c.expected(*v) for v in oracle.BINARY}
            self.assertEqual(oracle.dependencies(c, rows), {k: set(p) for k, p in c.lanes.items()}, c.name)

    def test_snapshot_uses_the_seed_even_after_a_complete_write(self):
        for c in cases():
            self.assertEqual(c.pins["snapshot"], ("t",) if c.width == 1 else ("t", "u"))
        for name in ("whole", "ifelse", "union", "union_high", "union_concat"):
            self.assertNotIn("t", Sample(name).pins["q"])
        for name in ("guard", "read", "if_read", "union_one", "union_read"):
            self.assertIn("t", Sample(name).pins["q"])

    def test_unknown_if_takes_the_false_path(self):
        for condition in "xz":
            self.assertEqual(Sample("ifelse").expected(condition, "z", "1", "0"), "0z")
            self.assertEqual(Sample("guard").expected(condition, "z", "1", "0"), "zz")
            self.assertEqual(Sample("if_read").expected(condition, "z", "1", "0"), "xz")

    @unittest.skipUnless(shutil.which("yosys"), "Requires Yosys")
    def test_swapping_mux_control_and_data_breaks_the_pin_label(self):
        with TemporaryDirectory() as tmp:
            site = Path(tmp)
            case = Sample("ifelse")
            oracle.prepare(site, case)
            oracle.run(site, "yosys", "-q", "-p", "read_verilog -sv top.sv; proc; write_json native.json")
            oracle.check_pins(site, case, "native")
            path = site / "native.json"
            net = json.loads(path.read_text())
            cells = net["modules"]["top"]["cells"].values()
            mux, = (cell["connections"] for cell in cells if cell["type"] == "$mux")
            mux["S"], mux["A"] = mux["A"], mux["S"]
            path.write_text(json.dumps(net))
            with self.assertRaisesRegex(ValueError, "wrong D pins"):
                oracle.check_pins(site, case, "native")

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"), "Requires Icarus")
    def test_replay_rejects_dropping_the_else_or_the_high_write(self):
        for complete, partial in (("ifelse", "guard"), ("union", "union_one")):
            with self.subTest(case=complete), TemporaryDirectory() as tmp:
                site = Path(tmp)
                case = Sample(complete)
                oracle.prepare(site, case)
                self.assertEqual(oracle.replay(site, case, "top"), 0)
                (site / "top.sv").write_text(Sample(partial).rtl)
                with self.assertRaisesRegex(ValueError, "expected"):
                    oracle.replay(site, case, "top")


if __name__ == "__main__":
    unittest.main()
