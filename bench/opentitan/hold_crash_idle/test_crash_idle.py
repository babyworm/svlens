"""Replay independently extracted receiver guards on the pinned Earlgrey RTL."""

import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import crash_idle
else:
    import crash_idle


def sample(path):
    return {
        s["name"]: int(s["data"][0], 2) if "data" in s else int(s["wave"][0])
        for s in json.loads(path.read_bytes())["signal"]
    }


class ReceiverTest(unittest.TestCase):
    def check_traffic(self, out, filename, count, **fixed):
        with (crash_idle.HERE / filename).open(newline="") as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual(len(rows), count)
        self.assertEqual(len({row["case"] for row in rows}), count)
        for row in rows:
            name = row.pop("case")
            with self.subTest(case=name):
                values = sample(out / f"{name}.json")
                expected = {**fixed, **{k: int(v) for k, v in row.items()}}
                self.assertEqual({k: values[k] for k in expected}, expected)

    def test_bank_recall_keeps_absent_sources(self):
        with (crash_idle.HERE / "lanes.csv").open(newline="") as stream:
            labels = list(csv.DictReader(stream))
        reports = [{"source": r["source"], "dest": r["dest"]} for r in labels if r["source"]]
        reports[0]["hold_check"] = {"status": "unproven"}
        # Duplicates must not compensate for a missing bank or missing check.
        scores = crash_idle.compare(labels, reports[:-1] + [reports[1]])
        self.assertEqual([r["matches"] for r in scores], [1, 2, 1, 0])
        self.assertEqual([r["checks"] for r in scores], [1, 0, 0, 0])

    @unittest.skipUnless(
        crash_idle.FILELIST.exists() and shutil.which("yosys"), "requires Earlgrey and Yosys/Slang"
    )
    def test_top(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            crash_idle.run(out)
            self.assertEqual(
                (out / "banks.csv").read_text(), (crash_idle.HERE / "expected.csv").read_text()
            )
            self.assertEqual(
                (out / "lanes.csv").read_bytes(), (crash_idle.HERE / "lanes.csv").read_bytes()
            )
            self.check_traffic(out, "cpu.csv", 5, rst_reg_we=1, dump_event=1, en=0, capture=0, changed=0)
            self.check_traffic(out, "wake.csv", 6, pwr_reg_we=1, hint=0, record=0, info=0, info_d=0, entry=0)
            self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 6)
            self.assertEqual(sample(out / "enable.json")["en_d"], 1)
            self.assertEqual(sample(out / "capture.json")["slots_d"], (1 << 128) - 1)
            self.assertEqual(sample(out / "hint_write.json")["hint_d"], 1)
            for cpu in (0, 1):
                values = sample(out / f"cpu{cpu}.json")
                self.assertEqual(values["sleeping"], cpu)
                self.assertEqual((values["hint"], values["fsm"], values["record"]), (1, 10, 1))
                self.assertEqual((values["fall"], values["entry"]), (1 - cpu, cpu))
                self.assertEqual(values["info_d"], (1 - cpu) << 5)
            self.assertEqual(sample(out / "reentry.json")["record_d"], 1)


if __name__ == "__main__":
    unittest.main()
