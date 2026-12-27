"""Probe lane precision, control-only edges and missing report rows."""
import csv
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import receivers
else:
    import receivers


def cell(kind, **pins):
    return {"type": "$" + kind, "connections": pins,
            "port_directions": {p: "output" if p in ("Q", "Y") else "input" for p in pins}}


def fixture(**extra):
    cells = {
        "q1": cell("dff", CLK=[50], D=[41], Q=[11]),
        "q0": cell("dff", CLK=[50], D=[40], Q=[10]),
        "buffer": cell("buf", A=[11, 14, 10], Y=[20, 21, 22]),
        "gate": cell("mux", A=[21, 22], B=[20, 21], S=[30], Y=[31, 32]),
        "rx": cell("dffe", CLK=[51], D=[31, 32], EN=[22], Q=[41, 40]),
        **extra,
    }
    return {"cells": cells, "netnames": {k: {"bits": v, "hide_name": 0} for k, v in {
        "tx": [10, 11], "rx": [40, 41], "same": [60, 61], "next": [62], "source": [50], "sink": [51],
    }.items()}}


def rows(top):
    return receivers.enumerate_paths(top, {"tx": 2}, ("source", "sink"))


class ReceiverTest(unittest.TestCase):
    def test_packed_alias_split_register_enable_and_next_ff(self):
        found = rows(fixture(next=cell("dff", CLK=[51], D=[41], Q=[62])))
        self.assertEqual({(r["source_bit"], r["dest_bit"], r["route"]) for r in found},
                         {(0, 0, "data"), (1, 1, "data"), (0, 0, "enable"), (0, 1, "enable")})
        self.assertEqual({r["dest"] for r in found}, {"top_earlgrey.rx"})

    def test_banked_mux_and_selector(self):
        found = rows(fixture(
            banks=cell("bmux", A=[21, 21, 22, 21], S=[30], Y=[33, 34]),
            select=cell("bwmux", A=[33, 34], B=[21, 21], S=[21, 20], Y=[35, 36]),
            same=cell("dff", CLK=[50], D=[35, 36], Q=[60, 61]),
        ))
        self.assertEqual({(r["source_bit"], r["dest_bit"], r["route"], r["clock"]) for r in found
                          if r["dest"].endswith(".same")}, {(0, 0, "data", "source"), (1, 1, "select", "source")})

    def test_unknown_operation_and_duplicate_drivers_fail(self):
        for extra in (cell("unknown", A=[10], Y=[37]), cell("buf", A=[10], Y=[22])):
            with self.assertRaises(ValueError):
                rows(fixture(other=extra))

    def test_report_never_selects_the_population(self):
        found = rows(fixture(same=cell("dff", CLK=[50], D=[20, 21], Q=[60, 61])))
        pairs = receivers.pairs(found)
        obs = receivers.compare(pairs, [])
        self.assertEqual(len(obs), 1)
        self.assertEqual(obs[0]["matches"], 0)
        self.assertEqual(obs[0]["data_lanes"], 2)
        self.assertEqual(obs[0]["control_lanes"], 2)
        hit = {"source": "top_earlgrey.tx", "dest": "top_earlgrey.rx"}
        obs = receivers.compare(pairs, [hit, dict(hit, hold_check={"status": "unproven"})])
        self.assertEqual(obs[0]["matches"], 2)
        self.assertEqual(obs[0]["checks"], 1)

    def test_unreported_endpoint_does_not_score_as_a_control(self):
        paths = rows(fixture())
        pair = receivers.pairs(paths)[0]
        other = dict(pair, source="other", dest="elsewhere")
        hit = {"source": "other", "dest": "elsewhere"}
        obs = receivers.compare([pair, other], [hit])
        self.assertEqual(len(obs), 4)
        self.assertEqual([r["matches"] for r in obs if not r["data_lanes"]], [None, None])
        obs = receivers.compare([pair, other], [hit, pair])
        self.assertEqual([r["matches"] for r in obs if not r["data_lanes"]], [0, 0])

    @unittest.skipUnless(shutil.which("yosys") and receivers.kdi.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_pinned_lanes(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            receivers.run(out)
            self.assertEqual((out / "pairs.csv").read_bytes(), Path(__file__).with_name("receivers.csv").read_bytes())
            with (out / "lanes.csv").open() as f:
                paths = list(csv.DictReader(f))
            self.assertEqual(len(paths), 2179)
            different = [r for r in paths if r["source_clock"] != r["clock"]]
            self.assertEqual(len(different), 1026)
            self.assertTrue(all(r["source_bit"] == r["dest_bit"] and int(r["source_bit"]) < 128
                                and r["route"] == "data" for r in different))


if __name__ == "__main__":
    unittest.main()
