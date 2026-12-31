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

    def test_next_pc_rejects_reset_or_lane_changes(self):
        bits = list(range(31))
        ff = {"type": "$dff", "parameters": {"CLK_POLARITY": "1"},
              "connections": {"Q": bits, "CLK": [99], "D": list(range(31, 62))}}
        drivers = {i: ("ff", ff, i) for i in bits}
        self.assertEqual(crash_idle.pc_data(drivers, bits, 99, lambda b: b), list(range(31, 62)))
        for altered in ({"type": "$aldff"}, {"parameters": {"CLK_POLARITY": "0"}},
                        {"connections": {**ff["connections"], "CLK": [98]}}):
            with self.assertRaises(ValueError):
                crash_idle.pc_data({**drivers, 5: ("ff", {**ff, **altered}, 5)}, bits, 99, lambda b: b)
        with self.assertRaises(ValueError):
            crash_idle.pc_data({**drivers, 5: drivers[6]}, bits, 99, lambda b: b)

    def test_pc_case_substitution(self):
        with (crash_idle.HERE / "pc_capture.csv").open(newline="") as stream:
            cases = list(csv.DictReader(stream))
        crash_idle.validate_pc_cases(cases)
        old = next(row for row in cases if row["case"] == "pc_old")
        for target in ("pc_prior", "pc_new", "pc_mix", "pc_early", "pc_stall"):
            with self.subTest(target=target), self.assertRaises(ValueError):
                crash_idle.validate_pc_cases([
                    {**old, "case": target} if row["case"] == target else row for row in cases
                ])
        with self.assertRaises(ValueError):
            crash_idle.validate_pc_cases(cases[:-1])

    def check_pc_capture(self, out):
        with (crash_idle.HERE / "pc_capture.csv").open(newline="") as stream:
            cases = list(csv.DictReader(stream))
        for row in cases:
            name = row["case"]
            with self.subTest(case=name):
                self.assertGreater((out / f"{name}.vcd").stat().st_size, 0)
                signals = json.loads((out / f"{name}.json").read_bytes())["signal"]
                crash_idle.check_pc_schedule(row, signals)
                with self.assertRaisesRegex(ValueError, "Unexpected stored"):
                    crash_idle.check_pc_schedule({**row, "stored": "1"}, signals)
        self.assertEqual((out / "pc_capture.log").read_text().count("no model found: SUCCESS!"), 6)

    def test_timing_labels(self):
        with (crash_idle.HERE / "timing.csv").open(newline="") as stream:
            cases = list(csv.DictReader(stream))
        old = next(row for row in cases if row["case"] == "coincident_old")
        for name, change in (
            ("locked", {**old, "case": "locked"}),
            ("coincident_mix", {**old, "case": "coincident_mix"}),
            ("prior", {"cpu_step": "3"}),
            ("locked", {"unlocked": "1"}),
            ("coincident_new", {"take_new": "ffffffff" * 3 + "fffffffe"}),
            ("coincident_mix", {"stored": "00000004" * 3 + "00000000"}),
            ("coincident_old", {"case": "unknown"}),
        ):
            with self.subTest(case=name, change=change), self.assertRaises(ValueError):
                crash_idle.validate_timing([{**r, **change} if r["case"] == name else r for r in cases])
        for altered in (cases + [old], cases[:-1]):
            with self.assertRaises(ValueError):
                crash_idle.validate_timing(altered)
        crash_idle.validate_timing(cases)

    def check_timing(self, out):
        with (crash_idle.HERE / "timing.csv").open(newline="") as stream:
            cases = list(csv.DictReader(stream))
        crash_idle.validate_timing(cases)
        for row in cases:
            name = row["case"]
            with self.subTest(case=name):
                self.assertGreater((out / f"{name}.vcd").stat().st_size, 0)
                signals = json.loads((out / f"{name}.json").read_bytes())["signal"]
                crash_idle.check_schedule(row, signals)
                with self.assertRaisesRegex(ValueError, "Unexpected slots"):
                    crash_idle.check_schedule({**row, "stored": "1"}, signals)
                if name == "prior":
                    tick = next(s for s in signals if s["name"] == "cpu_tick")
                    tick["wave"] = "40.10"
                    with self.assertRaisesRegex(ValueError, "Unexpected cpu_tick"):
                        crash_idle.check_schedule(row, signals)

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
            self.check_timing(out)
            self.check_pc_capture(out)
            self.check_traffic(out, "nextpc.csv", 6, skid_valid_q=0)
            self.assertEqual((out / "nextpc.log").read_text().count("no model found: SUCCESS!"), 3)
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
