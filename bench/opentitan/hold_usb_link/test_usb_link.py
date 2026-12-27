"""Replay the five USB sender cases and require non-vacuous controls."""

import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import usb_link
else:
    import usb_link


class UsbLinkTest(unittest.TestCase):
    def test_status_chain_rejects_swapped_lanes_and_bypasses(self):
        words = [list(range(n, n + 14)) for n in (0, 14, 28)]
        source, first, second = words
        good = [source, source, first, first, second, second]
        usb_link.check_status(*good)
        for i in (1, 3, 5):
            with self.subTest(word=i), self.assertRaises(ValueError):
                changed = good.copy()
                changed[i] = good[i][:10] + [good[i][11], good[i][10]] + good[i][12:]
                usb_link.check_status(*changed)
        with self.assertRaises(ValueError):
            usb_link.check_status(source, source, first, source, second, second)
        with self.assertRaises(ValueError):
            usb_link.check_status(source, source, first, first, first, first)

    def test_projection_requires_all_encodings_and_preserves_reset_scope(self):
        free = {f"{n:03b}000" for n in range(8)} | {"000001", "001010", "110111"}
        rows = list(usb_link.edge_rows("free", free))
        self.assertIn(("free", "001", "010", 1, 2), rows)
        self.assertIn(("free", "110", "111", "unreachable", 1), rows)
        with self.assertRaises(ValueError):
            list(usb_link.edge_rows("free", free - {"111000"}))

    def test_mixed_samples_do_not_change_steady_bits(self):
        self.assertEqual(usb_link.samples("001", "010"), {"000", "001", "010", "011"})
        self.assertEqual(usb_link.samples("101", "100"), {"100", "101"})
        self.assertEqual(usb_link.samples("011", "011"), {"011"})

    @unittest.skipUnless(shutil.which("yosys") and usb_link.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_earlgrey(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            usb_link.generate(out)
            self.assertEqual((out / "usb_link.csv").read_bytes(), (usb_link.HERE / "expected.csv").read_bytes())
            inventory = out / "status.csv"
            self.assertEqual(inventory.read_bytes(), (usb_link.HERE / "status.csv").read_bytes())
            with inventory.open() as f:
                lanes = list(csv.DictReader(f))
            self.assertEqual(len(lanes), 14)
            self.assertEqual([r["lane"] for r in lanes if "link_state_q" in r["source"]], ["11", "12", "13"])
            with (out / "usb_link.csv").open() as f:
                labels = list(csv.DictReader(f))
            self.assertEqual(len({r["source"] for r in labels}), 5)
            self.assertEqual([r["bits"] for r in labels if ".syncevent." in r["source"]], ["3", "3"])
            self.assertEqual([r["result"] for r in labels if "link_state_q" in r["source"]],
                             ["changes", "reset_invariant"])

            self.assertEqual((out / "edges.csv").read_bytes(), (usb_link.HERE / "edges.csv").read_bytes())
            with (out / "edges.csv").open() as f:
                edges = list(csv.DictReader(f))
            for scope, reachable in (("free", set(range(6))), ("j", {0, 1, 2})):
                group = [r for r in edges if r["scope"] == scope and r["min_edges_to_q"] != "unreachable"]
                self.assertEqual({int(r["link_q"], 2) for r in group}, reachable)
                self.assertEqual({int(r["link_d"], 2) for r in group}, reachable)
                self.assertTrue(any(r["link_q"] == "001" and r["link_d"] == "010"
                                    and r["changing_bits"] == "2" for r in group))

            self.assertEqual((out / "samples.csv").read_bytes(), (usb_link.HERE / "samples.csv").read_bytes())
            with (out / "samples.csv").open() as f:
                rows = [r for r in csv.DictReader(f) if r["scope"] == "j"]
            mixed = {(r["link_q"], r["link_d"], r["status2"]) for r in rows if r["sample"] == "mixed"}
            self.assertEqual(mixed, {(q, d, x) for q, d in (("001", "010"), ("010", "001"))
                                     for x in ("000", "011")})
            for tag in ("mixed_zero", "mixed_active", "intact"):
                vcd = (out / f"{tag}.vcd").read_text()
                for name in ("status1_q", "status2_q", "take_new", "pair_q"):
                    self.assertIn(name, vcd)

            with (out / "powered.csv").open() as f:
                powered = list(csv.DictReader(f))
            self.assertEqual([(r["link_q"], r["link_d"], int(r["first_edge"])) for r in powered], [
                ("000", "000", 1), ("000", "001", 9), ("001", "001", 10),
                ("001", "010", 147049), ("010", "010", 147050)])
            self.assertEqual((out / "powered.csv").read_bytes(), (usb_link.HERE / "powered.csv").read_bytes())

            with (out / "vbus.csv").open() as f:
                transitions = {(r["link_q"], r["link_d"]) for r in csv.DictReader(f)}
            self.assertEqual(transitions, {("000", "000"), ("000", "001"), ("001", "000"),
                                           ("001", "001"), ("001", "010"), ("010", "000"),
                                           ("010", "010")})
            self.assertEqual((out / "vbus.csv").read_bytes(), (usb_link.HERE / "vbus.csv").read_bytes())
            for name in ("powered_drop", "short_drop", "reconnect"):
                self.assertIn("link_q", (out / f"{name}.vcd").read_text())

            def witness(name):
                data = json.loads((out / (name + ".json")).read_bytes())
                return {
                    v["name"]: [int(x, 2) for x in v.get("data", v["wave"]) if x and set(x) <= {"0", "1"}]
                    for v in data["signal"]
                }

            write, clear = witness("write"), witness("clear")
            self.assertEqual((write["address_q"], write["address_d"]), ([0], [127]))
            self.assertEqual((clear["address_q"], clear["address_d"]), ([127], [0]))
            reset = witness("link_reset")
            self.assertEqual((reset["quiet"], reset["quiet_d"], reset["link_reset_o"]), ([1], [0], [1]))
            link = witness("power")["link_q"]
            self.assertEqual((link[0], link[-1]), (0, 1))
            self.assertEqual((out / "prove.log").read_text().count("SAT proof finished - no model found: SUCCESS!"), 13)
            for tag in ("five_high", "capture", "coincident"):
                vcd = (out / f"{tag}.vcd").read_text()
                for name in ("sys_tick", "usb_tick", "late_capture", "status1_q", "status2_q"):
                    self.assertIn(name, vcd)
            # Changing the pulse length preserves the transition sequence 0,1,0.
            # A validator that discards repeated samples would miss both errors.
            for tag, length in (("five_high", 4), ("capture", 7)):
                with self.subTest(tag=tag):
                    trace = json.loads((out / f"{tag}.json").read_bytes())["signal"]
                    sense = next(s for s in trace if s["name"] == "cio_sense_i")
                    sense["wave"] = "401" + "." * (length - 1) + "0" + "." * (11 - length)
                    with self.assertRaisesRegex(ValueError, "cio_sense_i"):
                        usb_link.check_capture(tag, trace)
            self.assertEqual((out / "capture.csv").read_bytes(), (usb_link.HERE / "capture.csv").read_bytes())

            seen = witness("disconnect")
            for word in ("sync2_q", "delay_q"):
                self.assertEqual(seen[word][0], 0)
                self.assertEqual(seen[word][-1] & 0b11000, 0b10000)
