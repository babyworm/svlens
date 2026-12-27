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
    def test_split_sensitive_report(self):
        pair = {"source": "pinflip", "dest": "stored_value_q"}
        rows = [dict(pair, group="usb_se0", proof="split_sensitive")]
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp, "report.json")
            for status, expected in (
                ("proven", "false_exclusion"),
                ("unproven", "reported"),
            ):
                check = {"status": status, "reason": "No path at this edge."}
                row = dict(pair, hold_check=check)
                report.write_text(json.dumps({"crossings": [row]}))
                self.assertEqual(
                    guard.compare(rows, report),
                    {("usb_se0", "split_sensitive", expected): 1},
                )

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
                    ("usb_se0", "split_sensitive"): 2,
                },
            )
            self.assertTrue((out / "endpoints.csv").is_file())
            for name in ("tx_open_state.json", "tx_pkt_start.json", "tx_overlap.json", "se0_pinflip_sens.json"):
                self.assertTrue((out / name).is_file())
                self.assertTrue(json.loads((out / name).read_bytes())["signal"])
            for dp, dn in ("01", "10"):
                path = out / f"se0_split_{dp}{dn}.json"
                signals = json.loads(path.read_bytes())["signal"]
                bits = {s["name"]: s["wave"][0] for s in signals}
                self.assertEqual((bits["pinflip_a"], bits["pinflip_b"]), (dp, dn))
                self.assertEqual(bits["split_both"], "1")
                self.assertEqual(bits["diff_any"], "0")


if __name__ == "__main__":
    unittest.main()
