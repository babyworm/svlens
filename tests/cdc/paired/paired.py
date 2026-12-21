"""Run the small paired RTL cases with the same clock constraints as the original review."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parent
GRADE = {"V": "VIOLATION", "C": "CAUTION", "I": "INFO"}


class PairedCDC(unittest.TestCase):
    def run_case(self, name, edits=(), sgdc_edits=()):
        source, = ROOT.glob(f"*/{name}.sv")

        def edited(path, changes):
            text = path.read_text()
            for before, after in changes:
                self.assertEqual(text.count(before), 1, (name, before))
                self.assertNotEqual(before, after)
                text = text.replace(before, after)
            return text

        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "design.sv").write_text(edited(source, edits))
            sgdc = edited(source.with_name("clocks.sgdc"), sgdc_edits)
            Path(tmp, "clocks.sgdc").write_text(sgdc)
            proc = subprocess.run([BINARY, "cdc", "--top", "top", "--sgdc", "clocks.sgdc",
                                   "--extended-checks", "--strict", "--format", "json",
                                   "-q", "-o", "out", "design.sv"], cwd=tmp, text=True,
                                  capture_output=True, timeout=30)
            self.assertIn(proc.returncode, range(255), (name, proc.stderr))
            report = json.loads(Path(tmp, "out/cdc_report.json").read_text())
        # A control cannot pass just because a declared clock was dropped.
        expected = []
        for line in sgdc.splitlines():
            if line.startswith("clock "):
                words = line.split()
                expected.append((words[2].removeprefix("top."), words[words.index("-domain") + 1],
                                 float(words[words.index("-period") + 1])))
        self.assertCountEqual([(c["signal"], c["domain"], c["period_ns"])
                               for c in report["structural"]["clocks"] if c["origin"] == "sgdc"], expected, name)
        self.ports = {p["port"]: p for p in report["structural"]["ports"]}
        rows = report["crossings"]
        gated = sum(r["category"] in ("VIOLATION", "CAUTION") for r in rows)
        self.assertEqual(proc.returncode, min(254, gated), name)
        return rows

    def sites(self, rows, rule, *expected):
        """Match the entire rule, including duplicates and unexpected extra receivers."""
        actual = [(r["category"], r["source"], r["dest"]) for r in rows if r["rule"] == rule]
        self.assertCountEqual(actual, [(GRADE[g], "top." + s, "top." + d) for g, s, d in expected], rule)

    def hit(self, rows, rule, grade, source, dest):
        matches = [r for r in rows if (r["rule"], r["source"], r["dest"]) ==
                   (rule, "top." + source, "top." + dest)]
        self.assertEqual(len(matches), 1, (rule, source, dest, matches))
        self.assertEqual(matches[0]["category"], GRADE[grade])
        return matches[0]
