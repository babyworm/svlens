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
            rows = guard.generate(out)
            self.assertEqual(len({(r["source"], r["dest"]) for r in rows}), len(rows))
            blocked = [r for r in rows if r["proof"] == "blocked"]
            self.assertEqual(sorted(Counter(r["source"] for r in blocked).values()), [24] * 3)
            self.assertEqual(len({r["dest"] for r in blocked}), 24)
            self.assertTrue((out / "endpoints.csv").is_file())
            self.assertIn("SAT proof finished - no model found", (out / "proof.log").read_text())
            self.assertIn("SAT solving finished - model found", (out / "proof.log").read_text())
            self.assertTrue((out / "overlap.json").is_file())
            self.assertTrue(json.loads((out / "overlap.json").read_bytes())["signal"])


if __name__ == "__main__":
    unittest.main()
