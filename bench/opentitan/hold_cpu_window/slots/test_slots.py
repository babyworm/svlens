import os
import tempfile
import unittest
from pathlib import Path

from bench.opentitan.hold_cpu_window.slots import slots


class SlotChecks(unittest.TestCase):
    def test_data_crosses_before_cpu_reset(self):
        rows = slots.labels()
        self.assertCountEqual([r["name"] for r in rows], ["load", "csr", "pc", "jump", "unarmed", "quiet"])
        for row in rows:
            with self.subTest(case=row["name"]):
                slots.check_data(row)

    def test_reset_cannot_rewrite_observation(self):
        row = next(row for row in slots.labels() if row["write"] and row["ndm"])
        for key, value in (("stored", row["after"]), ("after", row["pins"]),
                           ("old", row["pins"]), ("write", 0), ("ndm", 0)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                slots.check_data(dict(row, **{key: value}))

    def test_redirect_squashes_id_and_changes_next_pc(self):
        cases = {r["name"]: r for r in slots.labels()}
        row = cases["jump"]
        self.assertEqual(row["old"], cases["pc"]["old"])
        for key in ("id_valid", "pins"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                slots.check_data(dict(row, **{key: cases["pc"][key]}))

    def test_control_difference_changes_result(self):
        row = slots.labels()[0]
        sample = " ".join(row[k] for k in slots.OBSERVE)
        log = f"CTRL 35 1 1 1\nSAMPLE {sample} 0 0 0"
        with self.assertRaisesRegex(ValueError, "schedule"):
            slots.compare(log, row, ([[35, 1, 1, 0]], [0, 0, 0]))

    @unittest.skipUnless(os.environ.get("CPU_SLOTS_RTL"), "requires pinned RTL and Verilator")
    def test_pins(self):
        with tempfile.TemporaryDirectory() as out:
            slots.run(Path(out))


if __name__ == "__main__":
    unittest.main()
