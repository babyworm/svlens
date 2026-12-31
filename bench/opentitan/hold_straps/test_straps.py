"""Replay the strap-idle and JTAG reset checks against the pinned RTL."""
import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import straps
else:
    import straps


def read_witness(path):
    return {entry["name"]: int(entry["data"][0], 2) if "data" in entry else int(entry["wave"][0])
            for entry in json.loads(path.read_bytes())["signal"]}


class StrapProof(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and straps.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_hold_and_reset_routes(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            straps.run(out)
            rows = list(csv.DictReader((out / "pairs.csv").read_text().splitlines()))
            self.assertEqual(len({(row["source"], row["dest"]) for row in rows}), 52)
            self.assertEqual(len({row["dest"] for row in rows}), 26)
            self.assertEqual(sum(row["check"] == "strap_idle" for row in rows), 26)
            self.assertEqual(sum(row["check"] == "reset_blocked" for row in rows), 26)
            self.assertEqual(sum(row["clock"].endswith(".tck_n") for row in rows), 8)
            self.assertTrue(all(row["reset_n"].endswith(".trst_ni") for row in rows))
            for name, modes in (("boot", (1, 0, 1)), ("dft", (0, 1, 1)), ("reset", (0, 0, 0))):
                w = read_witness(out / f"{name}.json")
                self.assertEqual((w["strap"], w["continuous"], w["rst_n"]), modes)
                self.assertEqual(w["q"] ^ w["updated"], 3)
                if name == "boot":
                    self.assertEqual((w["state"], w["sampled"]), (5, 0))
                if name == "dft":
                    self.assertEqual((w["dft"], w["hold"]), (10, 0))
            for name, q, mask in (("rv", 2, 8191), ("lc", 1, 8191 << 13)):
                w = read_witness(out / f"split_{name}.json")
                self.assertEqual((w["scan"], w["pin_scan"], w["q"], w["delta"]), (5, 10, q, mask))
                w = read_witness(out / f"warm_{name}.json")
                self.assertEqual((w["scan"], w["rst_n"], w["strap"], w["continuous"]), (5, 1, 0, 0))
                self.assertEqual((w["q"], w["updated"], w["loads"], w["next_loads"]), (q, q, mask, mask))
            for name, enables in (("boot", (1, 0)), ("dft", (0, 1))):
                w = read_witness(out / f"{name}_lc.json")
                self.assertEqual((w["strap"], w["continuous"]), enables)
                self.assertEqual((w["scan"], w["rst_n"], w["q"], w["updated"]), (5, 1, 0, 1))
                self.assertEqual((w["loads"], w["next_loads"]), (0, 8191 << 13))
            w = read_witness(out / "scan_bypass.json")
            self.assertEqual((w["scan"], w["q"], w["loads"]), (10, 0, (1 << 26) - 1))
            self.assertEqual((out / "postreset.log").read_text().count("no model found: SUCCESS!"), 3)


if __name__ == "__main__":
    unittest.main()
