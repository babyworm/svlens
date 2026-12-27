"""Exercise the pinned HW_CFG transition cone, including non-idle controls."""
import csv
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import otp_idle
else:
    import otp_idle


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class OtpIdleTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and otp_idle.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_idle_and_controls(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            otp_idle.generate(out)
            self.assertEqual((out / "otp_idle.csv").read_text(), (otp_idle.HERE / "expected.csv").read_text())
            self.assertEqual((out / "masks.csv").read_bytes(), (otp_idle.HERE / "masks.csv").read_bytes())
            with (out / "masks.csv").open() as f:
                mask, = csv.DictReader(f)
            self.assertEqual(mask["minimum_pattern"], "-------0----")
            self.assertEqual(mask["rst_ni"], "1")
            changes = {int(code, 2) for code in mask["changing_codes"].split()}
            self.assertEqual(changes, {217, 945, 2290, 2588})
            idle = int(mask["reference"], 2)
            self.assertEqual([i for i in range(12) if all((idle ^ c) & (1 << i) for c in changes)], [4])
            # These tempting single-bit substitutes each leave one bank unprotected.
            lock, write = witness(out / "lock.json"), witness(out / "write.json")
            self.assertEqual((lock["state_raw_q"] >> 9 & 1, lock["gate_changed"]), (0, 1))
            self.assertEqual((write["state_raw_q"] >> 6 & 1, write["data_changed"]), (0, 1))
            self.assertEqual((out / "windows.csv").read_bytes(), (otp_idle.HERE / "windows.csv").read_bytes())
            self.assertEqual((out / "window.log").read_text().count("no model found: SUCCESS!"), 3)
            for tag, states, changes in (
                ("direct", [2472, 217], "401"),
                ("read", [2472, 4078, 217], "40.1"),
            ):
                with self.subTest(tag=tag):
                    trace = json.loads((out / f"{tag}.json").read_bytes())["signal"]
                    signals = {s["name"]: s for s in trace}
                    self.assertEqual([int(v, 2) for v in signals["state_raw_q"]["data"]], states)
                    self.assertEqual(signals["gate_q"]["data"], ["01011010"])
                    for name in ("counter_q", "data_q", "ecc_q"):
                        self.assertEqual(int(signals[name]["data"][0], 2), 0)
                    self.assertEqual(signals["gate_next"]["data"][-1], "10100101")
                    for name in ("gate_changed", "update"):
                        self.assertEqual(signals[name]["wave"], changes)
                    for name in ("data_changed", "buffer_reg_en"):
                        self.assertEqual(signals[name]["wave"], changes[:-1] + ".")
                    vcd = (out / f"{tag}.vcd").read_text()
                    for signal in ("free_bits", "ecc_q", "counter_q"):
                        self.assertIn(signal, vcd)
            with (out / "otp_idle.csv").open() as f:
                rows = list(csv.DictReader(f))
            proven = {r["signal"]: int(r["width"]) for r in rows if r["result"] == "proven"}
            prefix = "top_earlgrey.u_otp_ctrl.gen_partitions[2].gen_buffered.u_part_buf."
            self.assertEqual(proven, {prefix + "dout_gate_q": 8, prefix + "u_otp_ctrl_ecc_reg.data_q": 1920,
                                      prefix + "buffer_reg_en": 1})
            for r in rows:
                if r["result"] == "proven":
                    self.assertEqual((r["state_raw_q"], r["rst_ni"]), ("100110101000", "1"))
            self.assertEqual(len(rows), 7)
            for case, state, rst, signals in (
                ("write", 0b001110110001, 1, ["buffer_reg_en", "data_changed"]),
                ("lock", 0b000011011001, 1, ["gate_changed"]),
                ("reset", 0b100110101000, 0, ["gate_changed", "data_changed"]),
                ("leave", 0b100110101000, 1, ["state_changed"]),
            ):
                with self.subTest(case=case):
                    trace = witness(out / f"{case}.json")
                    self.assertEqual((trace["state_raw_q"], trace["rst_ni"]), (state, rst))
                    for signal in signals:
                        self.assertEqual(trace[signal], 1)
                    self.assertEqual(trace["gate_q"] != trace["gate_next"], bool(trace["gate_changed"]))
                    self.assertEqual(trace["data_q"] != trace["data_next"], bool(trace["data_changed"]))
                    if case == "leave":
                        self.assertEqual((trace["gate_changed"], trace["data_changed"], trace["buffer_reg_en"]), (0, 0, 0))
                        self.assertEqual(trace["state_d"], 0b111111101110)


if __name__ == "__main__":
    unittest.main()
