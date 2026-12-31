"""Check endpoint-specific influence and the USB register reset invariant."""
import csv
import json
import shutil
import tempfile
import unittest
from collections import Counter
from pathlib import Path

if __package__:
    from . import receiver
else:
    import receiver


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class UsbReceiver(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and receiver.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_receiver_reset_and_controls(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            receiver.run(out)
            expected = list(csv.DictReader((receiver.HERE / "cases.csv").read_text().splitlines()))
            rows = list(csv.DictReader((out / "results.csv").read_text().splitlines()))
            self.assertEqual(len({(r["source"], r["dest"]) for r in rows}), 108)
            self.assertEqual(rows, expected)
            self.assertEqual({r["from_reset"] for r in rows}, {"receiver_zero"})
            live = [r for r in rows if r["free_start"] == "sensitive"]
            self.assertEqual(Counter(r["source"].split(".")[-1] for r in live),
                             {"out_ep_current_o": 36, "in_ep_current_o": 12, "event_link_reset_q": 24})
            for row in live:
                bit = int(row["lane"])
                sample = witness(out / f"{row['port']}_{bit}.json")
                self.assertEqual(sample["reg_we"], 0)
                self.assertTrue(sample["q"])
                self.assertEqual(sample["select"], ("event_q", "in_ep", "out_ep").index(row["port"]))
                mask = 1 if row["port"] == "event_q" else 15
                self.assertNotEqual(sample[row["port"]], sample["alt"] & mask)
                self.assertEqual(sample["valid"], 1)
                self.assertTrue((sample["d"] ^ sample["other"]) & (1 << bit))
            wr = witness(out / "write.json")
            self.assertEqual((wr["q"], wr["reg_we"], wr["d"] & 0xfff), (0, 1, 0xfff))
            self.assertEqual((wr["reg_addr"], wr["reg_wdata"] & 0xfff), (0x28, 0xfff))
            pend = witness(out / "pend.json")
            self.assertEqual((pend["q"], pend["reg_we"], pend["d"] >> 24), (0xfff000, 0, 0xfff))


if __name__ == "__main__":
    unittest.main()
