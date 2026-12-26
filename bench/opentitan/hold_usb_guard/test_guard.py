"""Require both blocked USB one-edge guard paths and sensitized positive controls."""

import json
import shutil
import tempfile
import unittest
from collections import Counter
from pathlib import Path

if __package__:
    from . import guard
else:
    import guard


class UsbGuardTest(unittest.TestCase):
    @unittest.skipUnless(
        guard.FILELIST.exists() and shutil.which("yosys"),
        "requires OpenTitan and Yosys/Slang",
    )
    def test_usb_tx_phase_and_se0_pinflip_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            rows = guard.generate(out)
            self.assertEqual(len({(r["source"], r["dest"]) for r in rows}), len(rows))
            self.assertEqual(
                Counter((r["group"], r["proof"]) for r in rows),
                {
                    ("usb_tx", "blocked"): 78,
                    ("usb_tx", "open"): 104,
                    ("usb_tx", "absent"): 78,
                    ("usb_se0", "blocked"): 2,
                },
            )
            self.assertTrue((out / "endpoints.csv").is_file())
            for name in ("tx_open_state.json", "tx_pkt_start.json", "tx_overlap.json", "se0_pinflip_sens.json"):
                self.assertTrue((out / name).is_file())
                self.assertTrue(json.loads((out / name).read_bytes())["signal"])


if __name__ == "__main__":
    unittest.main()
