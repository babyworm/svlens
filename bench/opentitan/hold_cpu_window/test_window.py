"""Keep control reachability distinct from a successful data-hold check."""

import csv
import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import window
else:
    import window


class WindowTest(unittest.TestCase):
    def test_mode_polarity(self):
        expected = {
            "free": (False, False),
            "main_open": (True, False),
            "quiet_ndm": (False, True),
            "both": (True, True),
        }
        with (window.HERE / "expected.csv").open() as f:
            rows = list(csv.DictReader(f))
        self.assertEqual({r["profile"] for r in rows}, set(expected))
        for row in rows:
            main, ndm = expected[row["profile"]]
            sgdc = window.constraints(row)
            self.assertEqual("main_open_i -value 1" in sgdc, main)
            self.assertEqual("ndm_i -value 0" in sgdc, ndm)
            self.assertEqual(row["capture_reachable"] == "0", main and ndm)
            self.assertIn("reset -name rst_n -value 0 -async", sgdc)

    def test_no_vacuous_pass(self):
        row = {"source": "cpu_window.tx", "dest": "cpu_window.slots"}
        self.assertEqual(window.observation([row]), "not_checked")
        row["hold_check"] = {"status": "unproven", "reason": "No capture of tx is reachable from the start."}
        self.assertEqual(window.observation([row]), "unproven")
        row["hold_check"] = {"status": "proven", "receiver_invariant": True}
        self.assertEqual(window.observation([row]), "receiver_invariant")
        row["hold_check"] = {"status": "proven"}
        self.assertEqual(window.observation([row]), "review_proof_scope")
        with self.assertRaises(ValueError):
            window.observation([])

    @unittest.skipUnless(
        os.environ.get("CPU_WINDOW_CUT") and shutil.which("yosys") and shutil.which("yosys-abc"),
        "requires CPU_WINDOW_CUT and Yosys with ABC",
    )
    def test_existing_cut(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            window.run(out, cut=Path(os.environ["CPU_WINDOW_CUT"]))
            self.assertEqual((out / "results.csv").read_bytes(), (window.HERE / "expected.csv").read_bytes())
            self.assertTrue((out / "both/ready.vcd").is_file())
            self.assertFalse((out / "both/capture.vcd").exists())
            with (window.HERE / "expected.csv").open() as f:
                closed = next(r for r in csv.DictReader(f) if r["profile"] == "both")
            for pin in ("rst_n", "gate2", "ndm", "capture", "armed"):
                wave = json.loads((out / "both/ready.json").read_bytes())
                signal = next(s for s in wave["signal"] if s["name"] == pin)
                signal["wave"] = "4" + ("1" if pin in ("ndm", "capture") else "0") * 21
                bad = out / "mutated.json"
                bad.write_text(json.dumps(wave))
                with self.subTest(pin=pin), self.assertRaises(ValueError):
                    window.witness(bad, 21, closed, False)


if __name__ == "__main__":
    unittest.main()
