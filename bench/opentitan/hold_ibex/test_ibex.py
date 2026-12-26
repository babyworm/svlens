"""Regression for the local timer-to-CSR data path proof."""

import csv
import json
import shutil
import subprocess
import tempfile
import unittest
from collections import Counter
from pathlib import Path

from prove import RTL, prove, run


@unittest.skipUnless(RTL.is_dir(), "fetch the pinned OpenTitan tree first")
@unittest.skipUnless(shutil.which("yosys"), "requires Yosys with Slang")
class IbexTest(unittest.TestCase):
    def test_timer_cannot_write_pmp_or_triggers(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            prove(RTL, out)
            with (out / "targets.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len({r["dest"] for r in rows}), 34)
            self.assertEqual(sum(int(r["bits"]) for r in rows), 641)
            addresses = [int(r["write_address"], 16) for r in rows]
            expected = (
                list(range(0x3A0, 0x3A4)) * 4
                + list(range(0x3B0, 0x3C0))
                + [0x7A1, 0x7A2]
            )
            self.assertEqual(Counter(addresses), Counter(expected))
            self.assertEqual({r["fixed_edge_csr_data"] for r in rows}, {"independent"})

            # A direct bypass to PMP configuration bit 0 must invalidate the proof.
            path = out / "cut.json"
            design = json.loads(path.read_bytes())
            ports = design["modules"]["ibex_cs_registers"]["ports"]
            ports["d"]["bits"][0] = ports["timer"]["bits"][0]
            path.write_text(json.dumps(design))
            with self.assertRaises(subprocess.CalledProcessError):
                run(out, "bypass", (out / "check.ys").read_text())
            self.assertIn(
                "SAT proof finished - model found", (out / "bypass.log").read_text()
            )


if __name__ == "__main__":
    unittest.main()
