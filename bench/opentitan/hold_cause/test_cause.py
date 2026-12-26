"""Require a hold proof, a real capture and a failing control on each bit."""

import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

from prove_cause import FILELIST, HERE, extract, outcome, prove, shell


@unittest.skipUnless(shutil.which("yosys"), "requires Yosys with Slang")
class WindowTest(unittest.TestCase):
    def test_pulse_between_equal_samples(self):
        # A pulse returns to zero before the next fast edge. The following
        # capture, one clean window later, must not inherit its violation.
        setup = (
            "read_verilog -sv -formal window.sv; prep -top window; "
            "sat -verify -set fast 1 -set load 1 -set slow 0 -set src 0 -set src_d 0 "
            "-set-at 2 fast 0 -set-at 2 slow 1 -set-at 2 src_d 1 "
            "-set-at 3 fast 0 -set-at 3 slow 1 -set-at 3 src 1 "
        )
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            shutil.copy(HERE / "window.sv", out)
            for step, violation in ((4, 1), (5, 0)):
                cmd = (
                    setup
                    + f"-seq {step} -prove-skip {step - 1} -prove violation {violation}"
                )
                log = shell(out, "yosys", cmd, "pulse.log")
                self.assertIn("SAT proof finished - no model found: SUCCESS!", log)


@unittest.skipUnless(
    FILELIST.exists() and shutil.which("yosys") and shutil.which("yosys-abc"),
    "requires OpenTitan and Yosys with Slang and ABC",
)
class CauseTest(unittest.TestCase):
    def test_reject_partial(self):
        with tempfile.TemporaryDirectory() as d:
            witness = Path(d) / "truncated.txt"
            witness.write_text("# COUNTEREXAMPLE LENGTH: 0")
            for log in ("Property proved.", "was asserted in frame 12", "timeout"):
                with self.assertRaises(ValueError):
                    outcome(log, witness)

    def test_hold_and_controls(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            prove(FILELIST, out)

            net = out / "net.json"
            data = json.loads(net.read_bytes())
            data["modules"]["pwrmgr"]["cells"]["extra"] = {
                "type": "$dff",
                "connections": {},
            }
            net.write_text(json.dumps(data))
            with self.assertRaises(ValueError):
                extract(out, False)
            with (out / "labels.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([r["bit"] for r in rows], ["0", "1"])
            for row in rows:
                self.assertEqual(
                    (row["hold"], row["changed_capture"], row["bypass"]),
                    ("proved", "witness", "witness"),
                )


if __name__ == "__main__":
    unittest.main()
