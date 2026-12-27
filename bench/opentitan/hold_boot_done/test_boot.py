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
    @unittest.skipUnless(shutil.which("yosys") and boot.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            boot.run(out)
            self.assertEqual((out / "results.csv").read_bytes(), (boot.HERE / "expected.csv").read_bytes())

            def check(name, **expected):
                rows = json.loads((out / f"{name}.json").read_text())["signal"]
                values = {r["name"]: int(r["data"][0], 2) if "data" in r else int(r["wave"][0]) for r in rows}
                self.assertEqual({k: values[k] for k in expected}, expected)

            check("write", buffer_reg_en=1, data_changed=1)
            check("lock", gate_changed=1)
            check("leave", otp_d=0b111111101110)
            check("checking", invariant=1, second_q=0, matches_q=1, matches_d=0)
            check("stale", invariant=0, second_q=1, matches_q=1, matches_d=0, receiver_changed=1)
            check("open", invariant=1, second_q=1, settled=1, receiver_changed=1)


if __name__ == "__main__":
    unittest.main()
