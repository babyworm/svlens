"""Reject unguarded inputs, absent positives and a false guard."""

import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import guard
else:
    import guard


class GuardTest(unittest.TestCase):
    def test_missing_structural_pair_and_exclusions(self):
        rows = [
            {"source": "a", "dest": x, "proof": p}
            for x, p in zip(("b", "c", "d"), ("blocked", "absent", "open"), strict=True)
        ]
        result = guard.compare(rows, [])
        self.assertEqual([r["result"] for r in result], ["miss", "absent", "miss"])
        result = guard.compare(
            rows,
            [
                {
                    "source": "a",
                    "dest": "b",
                    "category": "INFO",
                    "rule": "Ac_cdc01",
                    "sync_type": "none",
                    "hold_check": {"status": "proven"},
                }
            ],
        )
        self.assertEqual(result[0]["result"], "excluded")

    @unittest.skipUnless(
        guard.FILELIST.exists() and shutil.which("yosys"),
        "requires Yosys and OpenTitan",
    )
    def test_sat_on_pinned_design_and_bypass(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            rows = guard.generate(out)
            self.assertEqual(len(rows), 198)
            self.assertEqual(sum(r["proof"] == "blocked" for r in rows), 180)
            net = json.loads((out / "decoder.json").read_bytes())
            ports = net["modules"]["decoder"]["ports"]
            # A load is now allowed to issue a CSR write.
            ports["access"]["bits"] = ports["load"]["bits"]
            (out / "decoder.json").write_text(json.dumps(net))
            with self.assertRaises(subprocess.CalledProcessError):
                guard.prove(out)
            self.assertIn(
                "SAT proof finished - model found", (out / "proof.log").read_text()
            )
            self.assertFalse((out / "endpoints.csv").exists())


if __name__ == "__main__":
    unittest.main()
