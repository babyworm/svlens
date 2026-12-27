"""Check settled boot guards and controls on the pinned RTL."""
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import boot
else:
    import boot


class BootGuards(unittest.TestCase):
    def test_control_reachability_does_not_promote_unreachable_traps(self):
        edges = {"0000", "0001", "0111", "1010", "1111"}
        self.assertEqual(boot.control_distances(edges, "00"), {"00": 0, "01": 1, "11": 2})
        # A missing old code can hide an outgoing transition.
        with self.assertRaises(ValueError):
            boot.control_distances(edges - {"1010"}, "00")

    def test_mixed_samples_detect_spurious_completions(self):
        self.assertEqual(boot.mixed_levels("010000", "001100"), "01")
        self.assertEqual(boot.mixed_levels("001100", "001100"), "1")
        self.assertEqual(boot.mixed_levels("110110", "000011"), "0")
        # Neither end of this artificial edge is Done. Mixing can produce 001100.
        self.assertEqual(boot.mixed_levels("010000", "001101"), "01")

    def test_minimum_masks_must_exclude_all_changing_encodings(self):
        self.assertEqual(boot.minimum_masks("11001", {"10010"}), ["00001", "00010", "01000"])
        # No individual bit excludes all three hazards.
        self.assertEqual(boot.minimum_masks("000", {"011", "110", "101"}), ["011", "101", "110"])
        with self.assertRaises(ValueError):
            boot.minimum_masks("11001", {"11001"})

    def test_partial_state_projection_is_not_a_proof(self):
        row = r"  \cmp_q    18    12    10010" + "\n"
        with self.assertRaises(ValueError):
            boot.projected_codes(row, "cmp_q", 5)
        end = "SAT solving finished - no more models found (after 1 distinct solutions)."
        self.assertEqual(boot.projected_codes(row + end, "cmp_q", 5), {"10010"})
        for truncated in ("", row + row, row.replace("10010", "1001x")):
            with self.assertRaises(ValueError):
                boot.projected_codes(truncated + end, "cmp_q", 5)

    @unittest.skipUnless(shutil.which("yosys") and boot.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            boot.run(out)
            self.assertEqual((out / "results.csv").read_bytes(), (boot.HERE / "expected.csv").read_bytes())

            self.assertEqual((out / "masks.csv").read_bytes(), (boot.HERE / "masks.csv").read_bytes())

            self.assertEqual((out / "rom_edges.csv").read_bytes(), (boot.HERE / "rom_edges.csv").read_bytes())

            def check(name, **expected):
                rows = json.loads((out / f"{name}.json").read_text())["signal"]
                values = {r["name"]: int(r["data"][0], 2) if "data" in r else int(r["wave"][0]) for r in rows}
                self.assertEqual({k: values[k] for k in expected}, expected)

            check("mixed_entry", rom_q=16, rom_d=12, sampled_first=1, settled=1)
            check("mixed_miss", rom_q=16, rom_d=12, sampled_first=0, settled=1)
            check("unordered", rom_q=12, sampled_first=1, matches_changed=1, invariant=0)
            check("write", buffer_reg_en=1, data_changed=1)
            check("lock", gate_changed=1)
            check("leave", otp_d=0b111111101110)
            check("checking", invariant=1, second_q=0, matches_q=1, matches_d=0)
            check("stale", invariant=0, second_q=1, matches_q=1, matches_d=0, receiver_changed=1)
            check("before_check", cmp_q=4, cmp_d=18, compare_done=0, matches_changed=0)
            check("unused_code", cmp_q=1, compare_done=0, matches_changed=0)
            check("otp_leave", otp_q=2472, otp_d=217, otp_update=0)
            check("otp_unused", otp_q=0, otp_d=217, otp_update=0)
            check("gate_only", gate_changed=1, data_changed=0, buffer_reg_en=0)
            check("write_only", gate_changed=0, data_changed=1, buffer_reg_en=1)
            check("open", invariant=1, second_q=1, settled=1, receiver_changed=1)


if __name__ == "__main__":
    unittest.main()
