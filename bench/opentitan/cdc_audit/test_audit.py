import tempfile
import unittest
from pathlib import Path

import audit


class TimingReview(unittest.TestCase):
    def setUp(self):
        self.row = dict(id="CAUTION-1", source="a", dest="b", source_domain="src",
                        dest_domain="dst", relationship="divided", rule="Ac_cdc01",
                        sdc_multicycle_setup_cycles=None, sdc_multicycle_hold_cycles=None,
                        sdc_multicycle_start_referenced=False, sdc_multicycle_ambiguous=False,
                        sdc_false_path=False)
        self.header = "source_domain\tdest_domain\toffset_ps\treason\n"

    def phases(self, body):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "phases.tsv"
            path.write_text(self.header + body)
            return audit.read_phases(path, [self.row])

    def test_offset(self):
        for delta in ("0", "-90", "+50"):
            result = audit.timing(self.row, self.phases(f"src\tdst\t{delta}\tfunctional\n"))
            self.assertEqual(result["offset_ps"], int(delta))
            self.assertIn("declared phase", result["review"])
            self.assertEqual(result["id"], "CAUTION-1")

    def test_reject_bad_input(self):
        for body in ("dst\tsrc\t0\twrong direction", "src\tdst\t1.5\tfraction",
                     "src\tdst\t0\t ", "src\tdst\t0\ta\nsrc\tdst\t0\tb"):
            with self.subTest(body=body), self.assertRaises(ValueError):
                self.phases(body)

    def test_exception_review(self):
        phases = self.phases("src\tdst\t0\tfunctional")
        for setup, hold, ambiguous, expected in [
                (2, None, False, "unpaired"), (None, 1, False, "unpaired"),
                (2, 1, False, "scope"), (None, None, True, "conflicting")]:
            row = dict(self.row, sdc_multicycle_setup_cycles=setup, sdc_multicycle_hold_cycles=hold,
                       sdc_multicycle_ambiguous=ambiguous)
            self.assertIn(expected, audit.timing(row, phases)["review"])


if __name__ == "__main__":
    unittest.main()
