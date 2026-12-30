"""Exercises the real clock transitions, including controls with no late capture."""

import shutil
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from bench.data_hold.opposite_edges import check_labels as oracle
from bench.data_hold.opposite_edges.designs import Sample, cases

SIM = shutil.which("iverilog") and shutil.which("vvp")
SAT = shutil.which("yosys")


class OppositeEdges(unittest.TestCase):
    def test_clocks_are_distinct_and_the_receiver_polarities_alternate(self):
        for case in cases():
            frames = oracle.schedule(case)
            a, b = ("clk_a", "clk_b") if case.name == "direct_half" else ("src_clk", "dst_clk")
            for pin, start, step in ((a, 3500, 7000), (b, 5000, 5000)):
                previous = frames[0][pin]
                edges = []
                for t, pins in frames.items():
                    if previous != pins[pin]:
                        edges.append(t)
                    previous = pins[pin]
                self.assertEqual(edges, list(range(start, 45001, step)), case.name)
            self.assertEqual([frames[t][b] for t in (25000, 30000, 35000)],
                             [0, 1, 0] if case.name == "reverse" else [1, 0, 1])

    def test_a_changed_receiver_does_not_imply_late_source_data(self):
        case = Sample("source_high")
        self.assertEqual(case.rtl, Sample("selector").rtl)
        self.assertIn("set_case_analysis -name src_i -value 1", case.sgdc or "")
        self.assertTrue(all(v["src_i"] for v in oracle.schedule(case).values()))
        self.assertEqual((case.late, case.changed), (False, True))
        rows = oracle.labels()
        self.assertEqual([(name, key) for name, row in rows.items() for key in oracle.CHECKS if "?" in row[key]],
                         [("source_high", "before_p")])

    @unittest.skipUnless(SIM and SAT, "Requires Icarus and Yosys")
    def test_rtl_and_arbitrary_initial_ff_proofs(self):
        with TemporaryDirectory() as work:
            oracle.verify(Path(work))

    @unittest.skipUnless(SIM and SAT, "Requires Icarus and Yosys")
    def test_changing_only_the_auxiliary_edge_breaks_both_oracles(self):
        for name, pin in (("selector", "dst_clk"), ("direct_half", "clk_b")):
            with self.subTest(name=name), TemporaryDirectory() as work:
                site, case = Path(work), Sample(name)
                row = oracle.labels()[name]
                rtl = case.rtl.replace(f"negedge {pin}", f"posedge {pin}")
                self.assertNotEqual(case.rtl, rtl)
                (site / "top.sv").write_text(rtl)
                with self.assertRaisesRegex(ValueError, "expected"):
                    oracle.replay(site, case, row)
                with self.assertRaisesRegex(ValueError, "proof did fail"):
                    oracle.prove(site, case, row)


if __name__ == "__main__":
    unittest.main()
