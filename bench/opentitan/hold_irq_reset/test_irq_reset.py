"""Check independent IRQ labels and require real counterexamples outside the mode."""

import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import irq_reset
else:
    import irq_reset


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class IrqResetTest(unittest.TestCase):
    def test_population(self):
        with (irq_reset.HERE / "expected.csv").open() as f:
            rows = list(csv.DictReader(f))
        self.assertEqual(len(rows), 114)
        self.assertEqual(len({r["source"] for r in rows}), 114)
        self.assertEqual(len({r["enable"] for r in rows}), 114)
        self.assertEqual(len({r["reg_we"] for r in rows}), 18)
        lanes = [i for r in rows for i in range(int(r["first_id"]), int(r["first_id"]) + int(r["width"]))]
        self.assertEqual(lanes, list(range(1, 65)) + list(range(71, 152)))
        timer, = [r for r in rows if r["first_id"] == "125"]
        self.assertEqual(timer["enable"], "top_earlgrey.u_rv_timer.u_reg.u_intr_enable0.q")
        self.assertTrue(all(r["base"] == r["step"] == "proven" for r in rows))

    @unittest.skipUnless(shutil.which("yosys") and irq_reset.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_earlgrey(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            irq_reset.generate(out)
            self.assertEqual((out / "irq_reset.csv").read_text(), (irq_reset.HERE / "expected.csv").read_text())
            pre = witness(out / "configured.json")
            self.assertEqual((pre["reg_we"], pre["irq_q"]), (0, 0))
            self.assertEqual(pre["irq_next"], (1 << 145) - 1)
            write = witness(out / "write.json")
            self.assertEqual(write["enable_q"], 0)
            self.assertEqual(write["reg_we"], (1 << 18) - 1)
            self.assertEqual(write["enable_next"], (1 << 145) - 1)
            self.assertEqual(write["timer_next"], 1)
