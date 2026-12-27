"""Require both the quiet prefix and an actual enable on the next edge."""
import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import response
else:
    import response


class Response(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and response.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_grant_to_write(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            response.run(out)
            expected = response.HERE / "expected.csv"
            self.assertEqual((out / "results.csv").read_bytes(), expected.read_bytes())
            with expected.open() as f:
                for row in csv.DictReader(f):
                    edge = int(row["first_possible_edge"])
                    wave = json.loads((out / row["witness"]).read_bytes())
                    signals = {s["name"]: s for s in wave["signal"]}
                    # Yosys may emit an initial blank column before step 1.
                    self.assertEqual(signals["granted"]["wave"].lstrip("4")[0], "1")
                    enable = signals[row["write_enable"]]["wave"].lstrip("4")
                    self.assertEqual(enable, "0" + "." * (edge - 1) + "1")
                    first = "00001" if row["write_enable"] == "nonce_reg_en" else "01000"
                    self.assertEqual(next(v for v in signals["gnt"]["data"] if v), first)
                    self.assertFalse({"key_out_q", "nonce_out_q", "seed_valid_q"} & signals.keys())


if __name__ == "__main__":
    unittest.main()
