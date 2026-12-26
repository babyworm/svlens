"""A valid proof has to cover both D pins even if the checker reports nothing."""

import csv
import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import gateway
else:
    import gateway


class GatewayReferenceTest(unittest.TestCase):
    def setUp(self):
        self.routes = [
            {
                "source": "top.source",
                "source_bit": i,
                "dest": gateway.PREFIX + "src_q",
                "plic_id": i + 1,
                "same_clock_net": False,
                "logic": "wire",
            }
            for i in range(2)
        ]

    def test_lane_controls_are_not_register_pairs(self):
        rows = gateway.references(self.routes)
        self.assertEqual(len(rows), 4)
        self.assertTrue(all(r["dest_bit"] == r["plic_id"] for r in rows))
        self.assertTrue(
            all(
                0 < r["control_dest_bit"] < 180
                and r["dest_bit"] != r["control_dest_bit"]
                for r in rows
            )
        )
        missing = gateway.score(rows, [])
        self.assertEqual([r["result"] for r in missing], ["miss", "miss"])
        observed = gateway.score(rows, [rows[0], rows[0]])
        self.assertCountEqual([r["result"] for r in observed], ["ambiguous", "miss"])

    def test_exclusion_and_same_net(self):
        self.routes[1].update(source="top.same", same_clock_net=True)
        rows = gateway.references(self.routes)
        bad = dict(
            rows[0],
            hold_check={"status": "proven"},
            rule="Ac_cdc01",
            category="INFO",
            sync_type="none",
        )
        self.assertCountEqual(
            [r["result"] for r in gateway.score(rows, [bad])],
            ["same_net", "same_net", "miss", "excluded"],
        )

    def test_illegal_route_or_alias_reuse(self):
        for bad in (
            {"plic_id": 0},
            {"plic_id": 180},
            {"source_bit": 0},
            {"dest": "other"},
        ):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                gateway.references([self.routes[0], dict(self.routes[1], **bad)])

    @unittest.skipUnless(
        shutil.which("yosys") and gateway.FILELIST.exists(),
        "requires OpenTitan and Yosys/Slang",
    )
    def test_pinned_design_and_mutations(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            gateway.generate(gateway.FILELIST, out)
            with (out / "endpoints.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 382)
            self.assertEqual({int(r["dest_bit"]) for r in rows}, set(range(1, 180)))
            self.assertEqual(
                {r["dest"] for r in rows},
                {gateway.PREFIX + name for name in ("ip_o", "ia")},
            )
            for row in rows:
                row["same_clock_net"] = row["same_clock_net"] == "True"
            self.assertEqual(
                sum(r["result"] == "miss" for r in gateway.score(rows, [])), 270
            )
            net = out / "gateway.json"
            design = json.loads(net.read_bytes())
            module = design["modules"]["gateway"]
            # Keep the same counts and names but cross two pending data lanes.
            for cell in module["cells"].values():
                c = cell["connections"]
                if c.get("Q") == module["ports"]["ip_o"]["bits"]:
                    c["D"][1], c["D"][2] = c["D"][2], c["D"][1]
                    break
            else:
                self.fail("Missing pending driver")
            net.write_text(json.dumps(design))
            with self.assertRaises(subprocess.CalledProcessError):
                gateway.prove(out)
            self.assertIn(
                "SAT proof finished - model found", (out / "gateway.log").read_text()
            )
            self.assertFalse((out / "endpoints.csv").exists())


if __name__ == "__main__":
    unittest.main()
