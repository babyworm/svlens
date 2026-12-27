"""Compare svlens with the pwrmgr cause proof and its source-toggle bypass."""

import csv
import hashlib
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import prove_cause
from prove_cause import FILELIST, HERE

sys.path.insert(0, str(HERE.parent))
import hold_ip
from evaluate import hold_result

sys.path.pop(0)

BINARY = os.environ.get("SVLENS") or shutil.which("svlens")
CAUSE = "pwrmgr.i_slow_fsm.cause_q"
TOGGLE = "pwrmgr.i_slow_fsm.cause_toggle_q"
DEST = "pwrmgr.i_cdc.pwrup_cause_o"


def variant(root, *, independent=False, bypass=False):
    files = FILELIST.read_text().splitlines()
    hashes = (HERE / "sources.sha256").read_text().splitlines()
    for line in hashes:
        digest, suffix = line.split()
        (path,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError("Unexpected RTL: " + suffix)

    def edit(name, old, new, count):
        (original,) = [f for f in files if f.endswith("/" + name)]
        rtl = Path(original).read_text()
        if rtl.count(old) != count:
            raise ValueError("Unexpected predicate in " + name)
        mutated = root / "hw/ip/pwrmgr/rtl" / name
        mutated.parent.mkdir(parents=True, exist_ok=True)
        mutated.write_text(rtl.replace(old, new))
        files[files.index(original)] = str(mutated)

    if independent:
        # Only the two slow FSM inputs use unmasked requests. Keep both
        # handshakes and all configuration transfers.
        edit("pwrmgr.sv", "(|slow_peri_reqs_masked.", "(|slow_peri_reqs.", 2)
    if bypass:
        # Match prove_cause.extract at the XOR, keeping the delayed toggle.
        edit(
            "pwrmgr_cdc.sv",
            "pwrup_cause_toggle_q2 ^ pwrup_cause_toggle_q;",
            "pwrup_cause_toggle_q2 ^ slow_pwrup_cause_toggle_i;",
            1,
        )

    local = root / "filelists/top_earlgrey.f"
    local.parent.mkdir(parents=True)
    local.write_text("\n".join(files) + "\n")
    return local


@unittest.skipUnless(
    FILELIST.exists() and shutil.which("yosys") and shutil.which("yosys-abc"),
    "requires OpenTitan and Yosys with Slang and ABC",
)
class IndependentTriggerProof(unittest.TestCase):
    def test_hold_and_controls(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            files = variant(root, independent=True)
            # The additional digest pins exactly the two edited lines.
            hashes = (HERE / "sources.sha256").read_text().splitlines()
            (old,) = [h for h in hashes if h.endswith("/pwrmgr.sv")]
            hashes[hashes.index(old)] = (
                "c5cc8e3ed0a17d8ce91a43dc75c58984cb5dd88870887b8df7e2c50e5791ce7d"
                " hw/ip/pwrmgr/rtl/pwrmgr.sv"
            )
            (root / "sources.sha256").write_text("\n".join(hashes) + "\n")
            shutil.copy(HERE / "window.sv", root)
            with patch.object(prove_cause, "HERE", root):
                prove_cause.prove(files, root / "pdr")
            with (root / "pdr/labels.csv").open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual([r["bit"] for r in rows], ["0", "1"])
            for row in rows:
                self.assertEqual(
                    (row["hold"], row["changed_capture"], row["bypass"]),
                    ("proved", "witness", "witness"),
                )


@unittest.skipUnless(FILELIST.exists(), "requires the pinned OpenTitan checkout")
class CauseRegression(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BINARY:
            raise RuntimeError(
                "pass the svlens binary as the first argument or set SVLENS"
            )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            cls.reports = {}
            for name, independent, bypass in (
                ("original", False, False),
                ("bypass", False, True),
                ("independent", True, False),
                ("independent_bypass", True, True),
            ):
                work = root / name
                variant(work, independent=independent, bypass=bypass)
                with patch.object(hold_ip, "ROOT", work):
                    cls.reports[name] = hold_ip.run(BINARY, "pwrmgr", work)

    def cause(self, rows):
        matches = [r for r in rows if r["source"] == CAUSE and r["dest"] == DEST]
        self.assertEqual(len(matches), 1)
        row = matches[0]
        self.assertEqual(row["relationship"], "asynchronous")
        self.assertFalse(row.get("declaration"))
        return row

    def test_original_has_unresolved_configuration(self):
        row = self.cause(self.reports["original"])
        self.assertEqual(hold_result(row), "unproven")
        check = row["hold_check"]
        self.assertNotIn("step_limit", check)
        self.assertRegex(check["reason"], r"slow_(wakeup|reset)_en_o")

    def test_configuration_dependency_matches_the_searched_bit(self):
        rows = self.reports["original"]
        check = self.cause(rows)["hold_check"]
        self.assertEqual(check["status"], "unproven")
        self.assertFalse(check["trace"])
        self.assertIn("dependency_check", check)
        # The first reader in the original group is [4]. The first
        # single-bit search that finds a change reads [0].
        dep = check["dependency_check"]
        self.assertEqual(dep["source"], "pwrmgr.u_reg.u_wakeup_en_en_0.q")
        self.assertEqual(dep["source_select"], "[0]")
        self.assertEqual(dep["dest"], "pwrmgr.i_cdc.slow_wakeup_en_o")
        self.assertEqual(dep["dest_select"], "[0]")
        self.assertIn("slow_wakeup_en_o[0]", check["reason"])
        self.assertIn("u_wakeup_en_en_0.q[0]", check["reason"])
        (config,) = [
            r
            for r in rows
            if r["source"] == dep["source"] and r["dest"] == dep["dest"]
        ]
        self.assertEqual(hold_result(config), "violated")
        self.assertTrue(config["hold_check"]["trace"])
        self.assertNotIn("dependency_check", config["hold_check"])

    def test_quasi_static_lists_every_mask_and_keeps_its_own_trace(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            sgdc = work / "masks.sgdc"
            sgdc.write_text(
                "current_design pwrmgr\n"
                "clock -name clk_i -domain FAST -period 10\n"
                "clock -name clk_slow_i -domain SLOW -period 50\n"
                "quasi_static -name {u_reg.u_wakeup_en_en_*.q u_reg.u_reset_en_en_*.q}\n"
            )
            rows = hold_ip.run(BINARY, "pwrmgr", work, sgdc=sgdc)
        hold = self.cause(rows)["hold_check"]
        self.assertEqual(hold["status"], "proven")
        masks = [
            r for r in rows
            if r["dest"] in ("pwrmgr.i_cdc.slow_wakeup_en_o", "pwrmgr.i_cdc.slow_reset_en_o")
            and r["source"].startswith("pwrmgr.u_reg.")
        ]
        self.assertEqual(len(masks), 7)
        expected = {r["source"].removeprefix("pwrmgr.") for r in masks}
        self.assertCountEqual(
            [s.split()[2] for s in hold["assumptions"] if s.startswith("SGDC quasi_static ")],
            expected,
        )
        for row in masks:
            self.assertEqual(row["declaration"]["kind"], "quasi-static")
            self.assertEqual(hold_result(row), "violated")
            self.assertTrue(row["hold_check"]["trace"])

    def test_independent_triggers_stable(self):
        row = self.cause(self.reports["independent"])
        self.assertEqual(hold_result(row), "stable", row.get("hold_check"))
        self.assertNotIn("dependency_check", row["hold_check"])

    def test_source_toggle_bypass(self):
        for name in ("bypass", "independent_bypass"):
            with self.subTest(design=name):
                rows = self.reports[name]
                self.assertIn(hold_result(self.cause(rows)), {"violated", "unproven"})
                self.assertTrue(
                    any(r["source"] == TOGGLE and r["dest"] == DEST for r in rows)
                )

    def test_configuration_violations(self):
        with (HERE.parent / "hold_cases/expected.csv").open() as f:
            expected = {
                (f"pwrmgr.u_reg.{r['register']}.q", f"pwrmgr.i_cdc.{r['capture']}")
                for r in csv.DictReader(f)
            }
        self.assertEqual(len(expected), 12)
        for name, rows in self.reports.items():
            with self.subTest(design=name):
                configs = [r for r in rows if (r["source"], r["dest"]) in expected]
                self.assertCountEqual(
                    [(r["source"], r["dest"]) for r in configs], expected
                )
                for row in configs:
                    self.assertEqual(hold_result(row), "violated", row["source"])
                    self.assertEqual(row["category"], "VIOLATION")
                    self.assertTrue(row["hold_check"]["trace"])


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = sys.argv.pop(1)
    unittest.main()
