"""Small label and evidence checks. Run the real cut only on request."""

import csv
import os
import sys
import tempfile
import unittest
from pathlib import Path

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from bench.opentitan.hold_flash_completion import check


def expected():
    with (check.HERE / "expected.csv").open() as f:
        return {
            r["profile"]: {k: int(v) for k, v in r.items() if k != "profile"}
            for r in csv.DictReader(f)
        }


class CompletionTest(unittest.TestCase):
    def test_latency_and_controls(self):
        rows = expected()
        one_page = 1 + 1 + 256 * (1 + 2 + 1 + 2) + 1
        lower = (1 + 2 * 256) * one_page + 3 * 2 + 1
        for name, delay in [
            ("after", 0),
            ("extra_read", 2),
            ("stall37", 37),
            ("request_ends", 0),
        ]:
            self.assertEqual(rows[name]["ack_edge"], lower + delay)
        for name in ("no_request", "early_error", "last_error"):
            self.assertEqual(rows[name]["ack_edge"], 0)
            self.assertEqual(rows[name]["ff1_edge"], 0)

    def test_phases_count_one_ack(self):
        rows = expected()
        for offset in range(4):
            r = rows[f"phase{offset}"]
            edge = r["ack_edge"]
            wait = 1 + (offset - edge - 1) % 4
            self.assertEqual(r["ff1_edge"], edge + wait)
            self.assertEqual(r["ff2_edge"], edge + wait + 4)
            self.assertEqual(r["pending_capture"], 1)
            self.assertEqual(r["changed"], 1)
            self.assertEqual(r["late"], 1 + int(wait == 4))
        self.assertEqual(rows["first_io_late"]["changed"], 0)
        self.assertEqual(rows["first_io_late"]["pending_capture"], 1)
        self.assertEqual(rows["before"]["ff1_edge"] - rows["after"]["ff1_edge"], 4)

    def test_reject_missing_and_stale_evidence(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            (out / "observed.csv").write_text("old\n")
            (out / "walk.csv").write_text("profile,ack_edge\nafter,0\n")
            with self.assertRaises(ValueError):
                check.validate(out)
            self.assertFalse((out / "observed.csv").exists())
            (out / "walk.csv").write_bytes((check.HERE / "expected.csv").read_bytes())
            with self.assertRaisesRegex(ValueError, "evidence"):
                check.validate(out)

    def test_protect_source_template(self):
        with self.assertRaisesRegex(ValueError, "output"):
            check.run(check.HERE, Path("nonexistent-net.json"))

    @unittest.skipUnless(os.getenv("HOLD_FLASH_NET"), "requires HOLD_FLASH_NET")
    def test_pinned_controls(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            check.run(out, Path(os.environ["HOLD_FLASH_NET"]))
            self.assertEqual(
                (out / "observed.csv").read_bytes(),
                (check.HERE / "expected.csv").read_bytes(),
            )
            self.assertTrue((out / "coincident.vcd").stat().st_size)
            path = out / "walk.csv"
            path.write_text(path.read_text().replace("789514", "789513", 1))
            with self.assertRaises(ValueError):
                check.validate(out)


if __name__ == "__main__":
    unittest.main()
