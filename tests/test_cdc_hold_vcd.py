"""Keep each VCD witness tied to the reported hold, independently of severity."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BIN = Path(sys.argv.pop(1)).resolve()
HOLD = Path(__file__).resolve().parent / "cdc/hold"
RTL = [
    HOLD / f"{name}.sv"
    for name in ("payload_hold", "hold_search", "hold_rules", "initial_state")
]
TOP = """module top(input logic clk_a, clk_b, rst_n, send, aux, input logic [7:0] d,
           output logic [7:0] x, y, z, w, output logic q);
    run_payload_clear bad(.q(x), .o(), .*);
    run_bit caution(.q(y), .o(), .*);
    held_2phase good(.q(z), .o(), .*);
    open_initial_value unknown(.q(w), .o(), .*);
    startup boot(.d(d[0]), .*);
endmodule
"""


class HoldVcd(unittest.TestCase):
    def run_case(self, root, *extra, mode="cdc"):
        fmt = "--cdc-format" if mode == "all" else "--format"
        (root / "top.sv").write_text(TOP)
        return subprocess.run(
            [
                BIN,
                mode,
                "--top",
                "top",
                *RTL,
                "top.sv",
                fmt,
                "all",
                "-o",
                "out",
                "-q",
                *extra,
            ],
            cwd=root,
            text=True,
            capture_output=True,
            check=False,
        )

    def test_opt_in_uses_hold_status(self):
        for mode in ("cdc", "all"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as tmp:
                self.check_report(Path(tmp), mode)

    def check_report(self, root, mode):
        report = root / "out" / ("cdc" if mode == "all" else "") / "cdc_report.json"
        before = self.run_case(root, mode=mode)
        self.assertIn(before.returncode, range(255), before.stderr)
        original = json.loads(report.read_text())["crossings"]
        self.assertFalse(list(root.rglob("*.vcd")))
        self.assertFalse(
            any("vcd" in (row.get("hold_check") or {}) for row in original)
        )
        directory = Path("wave files/holds")
        option = "--cdc-data-hold-vcd" if mode == "all" else "--data-hold-vcd"
        after = self.run_case(root, option, directory, mode=mode)
        self.assertEqual(after.returncode, before.returncode, after.stderr)
        rows = json.loads(report.read_text())["crossings"]
        holds = [r["hold_check"] for r in rows if r.get("hold_check")]
        self.assertCountEqual(
            [h["status"] for h in holds],
            ["violated", "violated", "unproven", "conditional", "proven"],
        )
        expected = []
        for index, row in enumerate(rows, 1):
            hold = row.get("hold_check") or {}
            if hold.get("status") != "violated":
                continue
            path = directory / f"hold-{index}.vcd"
            self.assertEqual(hold.pop("vcd"), str(path))
            self.assertEqual(hold.pop("vcd_change_step"), 4)
            self.assertEqual(hold.pop("vcd_capture_step"), 5)
            expected.append(root / path)
            for ext in (".md", ".html"):
                self.assertIn(str(path), report.with_suffix(ext).read_text())
            self.check_wave((root / path).read_text(), row)
        self.assertCountEqual(root.rglob("*.vcd"), expected)
        self.assertEqual(rows, original)
        index_text = (root / directory / "hold-index.md").read_text()
        self.assertIn("# Data-hold violations", index_text)
        for path in expected:
            self.assertIn(f"]({path.name})", index_text)
        self.assertIn("top.bad.data_a", index_text)
        self.assertIn("top.caution.data_a", index_text)
        self.assertNotIn("top.boot.", index_text)

    def check_wave(self, wave, row):
        header, body = wave.split("$enddefinitions", 1)
        self.assertIn("Data-hold violation.", header)
        for key in ("source", "dest"):
            self.assertIn(row[key], header)
            self.assertIn(f"{row[key + '_file']}:{row[key + '_line']}", header)
        for clock in ("clk_a", "clk_b"):
            self.assertIn(clock, header)
        # These are event pulses. Both fixtures have clock order a,b,b,a,b.
        tracked = row["source"] == "top.bad.data_a"
        markers = {
            "source_edge": [10, 40],
            "dest_edge": [20, 30, 50],
            "source_changed": [10, 40] if tracked else [40],
            "late_change": [40],
            "capture": [50],
            "hold_violation": [50],
        }
        expected = {
            name: [(0, "0")] + [v for t in starts for v in ((t, "1"), (t + 5, "0"))]
            for name, starts in markers.items()
        }
        # The last edge is a capture predicate. Its post-edge state is unknown.
        if tracked:
            expected[r"\bad.data_a[0]"] = [(0, "0"), (10, "1"), (40, "0"), (50, "x")]
        ids = {}
        for line in header.splitlines():
            fields = line.split()
            if fields[:1] == ["$var"] and fields[4] in expected:
                self.assertEqual(fields[2], "1")
                ids[fields[3]] = fields[4]
        self.assertCountEqual(ids.values(), expected.keys())
        events = {name: [] for name in expected}
        time = 0
        for line in body.splitlines():
            line = line.strip()
            if line.startswith("#"):
                self.assertGreaterEqual(int(line[1:]), time)
                time = int(line[1:])
            elif line[1:] in ids:
                history = events[ids[line[1:]]]
                if not history or history[-1][1] != line[0]:
                    history.append((time, line[0]))
        self.assertEqual(events, expected)

    def test_post_edge_clear(self):
        # The active edge sees aux=0. Only after that edge does aux clear
        # the source, in time to invalidate the next receiving edge.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proc = subprocess.run(
                [BIN, "cdc", "--top", "run_flush", *RTL, "-q", "--hold-vcd", "waves"],
                cwd=root,
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertIn(proc.returncode, range(255), proc.stderr)
            (path,) = (root / "waves").glob("*.vcd")
            lines = path.read_text().splitlines()
            source = (HOLD / "hold_rules.sv").read_text().splitlines()
            start = next(
                i
                for i, line in enumerate(source)
                if line.startswith("module run_flush ")
            )
            for flop in ("data_a", "data_b"):
                line = next(
                    i + 1
                    for i in range(start, len(source))
                    if "always_ff" in source[i] and f"{flop} <=" in source[i]
                )
                self.assertIn(f"hold_rules.sv:{line}", path.read_text())
            names = {
                f[4]: f[3] for line in lines if (f := line.split()) and f[0] == "$var"
            }
            self.assertNotIn(r"\after_aux", names)
            time = 0
            values = {}
            for line in lines:
                if line.startswith("#"):
                    time = int(line[1:])
                elif line[1:] == names[r"\aux"]:
                    values[time] = line[0]
            self.assertEqual(values, {0: "x", 8: "0", 30: "1", 38: "0"})

    def test_write_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            before = self.run_case(root)
            self.assertIn(before.returncode, range(255), before.stderr)
            rows = json.loads((root / "out/cdc_report.json").read_text())["crossings"]
            index = next(
                i
                for i, r in enumerate(rows, 1)
                if (r.get("hold_check") or {}).get("status") == "violated"
            )
            obstacle = root / "waves" / f"hold-{index}.vcd"
            obstacle.mkdir(parents=True)
            proc = self.run_case(root, "--hold-vcd", "waves")
            self.assertEqual(proc.returncode, 255, proc.stderr)
            self.assertIn(obstacle.name, proc.stderr)
            self.assertTrue(obstacle.is_dir())

    def test_invalid_directory_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            obstacle = root / "occupied"
            obstacle.write_text("keep")
            proc = self.run_case(root, "--hold-vcd", obstacle)
            self.assertEqual(proc.returncode, 255, proc.stderr)
            self.assertIn("occupied", proc.stderr)
            self.assertEqual(obstacle.read_text(), "keep")


if __name__ == "__main__":
    unittest.main()
