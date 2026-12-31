"""Check the clock words independently of the fixed-period RTL proofs."""

import csv
import math
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

if __package__:
    from . import formal
else:
    import formal


class FormalTest(unittest.TestCase):
    @unittest.skipUnless(all(shutil.which(x) for x in ("yosys", "sby", "z3", "yosys-abc")), "requires formal tools")
    def test_spurious_capture_does_not_cover_delivery(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rtl = (formal.HERE / "staged.sv").read_text()
            rtl = rtl.replace("assign accept = send", "assign accept = 1'b0")
            rtl = rtl.replace("assign take = ready && seen != ack;", "assign take = 1'b1;")
            rtl = rtl.replace("data_b <= data_a;", "data_b <= 1'b1;")
            (root / "staged.sv").write_text(rtl)
            shutil.copy(formal.HERE / "monitor.sv", root)
            with patch.object(formal, "HERE", root), self.assertRaisesRegex(ValueError, "No traffic witness"):
                formal.prove(root / "spurious", "delivery", formal.schedule(10, 2), "1", "high")

    def test_rotations(self):
        for pa, pb in ((10, 13), (10, 4), (10, 2)):
            word = formal.schedule(pa, pb)
            actual = {word[i:] + word[:i] for i in range(len(word))}
            period = math.lcm(pa, pb)
            self.assertEqual(len(actual), period // pa + period // pb)
            expected = set()
            for offset in range(pb):
                edges = [(pa * i, "A") for i in range(period // pa)]
                edges += [(pb * i + offset + 0.5, "B") for i in range(period // pb)]
                start = "".join(k for _, k in sorted(edges))
                expected.update(start[i:] + start[:i] for i in range(len(start)))
            self.assertEqual(actual, expected)

    @unittest.skipUnless(all(shutil.which(x) for x in ("yosys", "sby", "z3", "yosys-abc")), "requires formal tools")
    def test_properties(self):
        with tempfile.TemporaryDirectory() as tmp:
            rows = formal.run(Path(tmp))
            with (Path(__file__).parent / "formal.csv").open() as f:
                self.assertEqual(rows, list(csv.DictReader(f)))
