"""Require both blocked CDC paths and a sensitized same-edge control."""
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


class KeymgrGuardTest(unittest.TestCase):
    @unittest.skipUnless(guard.FILELIST.exists() and shutil.which("yosys"), "requires OpenTitan and Yosys/Slang")
    def test_independent_population_and_early_completion(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            rows = guard.generate(out, cross_state=True)
            self.assertEqual(len({(r["source"], r["dest"]) for r in rows}), len(rows))
            blocked = [r for r in rows if r["proof"] == "blocked"]
            self.assertEqual(sorted(Counter(r["source"] for r in blocked).values()), [24] * 3)
            self.assertEqual(len({r["dest"] for r in blocked}), 24)
            self.assertTrue((out / "endpoints.csv").is_file())
            self.assertIn("SAT proof finished - no model found", (out / "proof.log").read_text())
            self.assertIn("SAT solving finished - model found", (out / "proof.log").read_text())
            self.assertTrue((out / "overlap.json").is_file())
            self.assertTrue(json.loads((out / "overlap.json").read_bytes())["signal"])
            proof = (out / "cross_state.log").read_text()
            self.assertEqual(proof.count("SAT proof finished - no model found: SUCCESS!"), 1)
            self.assertEqual(proof.count("SAT solving finished - model found:"), 3)
            signals = json.loads((out / "split.json").read_bytes())["signal"]
            states = {s["name"]: s["data"][0] for s in signals if s["name"] in ("state_a", "state_b")}
            self.assertRegex(states["state_a"], "^[01]{3}$")
            self.assertRegex(states["state_b"], "^[01]{3}$")
            self.assertNotEqual(states["state_a"], states["state_b"])
            self.assertTrue(any(s["name"] == "both" and s["wave"].startswith("1") for s in signals))


if __name__ == "__main__":
    unittest.main()
