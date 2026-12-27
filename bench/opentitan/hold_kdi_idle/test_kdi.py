"""Check KDI update gates independently of the sender's current payload."""
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import kdi
else:
    import kdi


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class KdiIdle(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and kdi.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_response_gap(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            kdi.run(out)
            dispatch = witness(out / "dispatch.json")
            self.assertEqual((dispatch["pending"], dispatch["quiet_d"], dispatch["held"]), (1, 0, 1))
            for prefix, pending in (("prior", 0), ("active", 1)):
                for signal, expected in (("valid", (1, 0, 1)), ("ack", (0, 1, 0))):
                    sample = witness(out / f"{prefix}_{signal}.json")
                    self.assertEqual((sample["pending"], sample["held"]), (pending, 0))
                    self.assertEqual((sample["valid"], sample["ack"]), (int(signal == "valid"), int(signal == "ack")))
                    self.assertEqual(tuple(sample["changed_" + k] for k in "knv"), expected)
                    self.assertEqual(tuple(sample["we_" + k] for k in "knv"), expected)


if __name__ == "__main__":
    unittest.main()
