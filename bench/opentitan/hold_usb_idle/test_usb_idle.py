"""Check the two USB idle contracts and pending packet controls."""

import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import usb_idle
else:
    import usb_idle


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class UsbIdleTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and usb_idle.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_earlgrey(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            usb_idle.generate(out)
            self.assertEqual((out / "usb_idle.csv").read_bytes(), (usb_idle.HERE / "expected.csv").read_bytes())
            with (out / "usb_idle.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([r["result"] for r in rows], ["proven"] * 5 + ["witness"] * 4
                             + ["proven"] * 2 + ["witness"] * 2 + ["proven"] * 4 + ["witness"] * 2)
            for tag in ("in_ep", "out_ep", "frame"):
                obs = witness(out / f"pending_{tag}.json")
                self.assertEqual((obs["usb_dp_i"], obs["usb_dn_i"], obs["usb_d_i"]), (1, 0, 1))
                self.assertEqual((obs["rst_ni"], obs["idle"], obs["pkt_end_o"]), (1, 0, 1))
                self.assertNotEqual(obs[tag + "_q"], obs[tag + "_next"])
            obs = witness(out / "reset.json")
            self.assertEqual((obs["rst_ni"], obs["pkt_end_o"]), (0, 0))
            for tag in ("in_ep", "out_ep", "frame"):
                self.assertNotEqual(obs[tag + "_q"], 0)
                self.assertEqual(obs[tag + "_next"], 0)
            obs = witness(out / "stale_system.json")
            self.assertEqual((obs["usb_dp_i"], obs["link_reset"], obs["pulse"]), (1, 0, 1))
            self.assertEqual((obs["state"], obs["step"]), (0b0010000, 0b1100000))
            obs = witness(out / "stale_usb.json")
            self.assertEqual((obs["usb_dp_i"], obs["link_reset"], obs["pulse"]), (1, 1, 0))
            self.assertEqual((obs["state"], obs["step"]), (0b0000100, 0b0001000))
            obs = witness(out / "write_pinflip.json")
            self.assertEqual((obs["safe"], obs["reg_we"], obs["pinflip_q"], obs["pinflip_next"]), (1, 1, 0, 1))
            obs = witness(out / "stale_filter.json")
            self.assertEqual((obs["cio_dp_i"], obs["rx_dp"], obs["seen_q"], obs["seen_next"]), (1, 0, 0, 1))
            self.assertEqual((obs["safe"], obs["se0_q"] & 31), (0, 31))
