"""Check both CSR decoders, the LC request path and Flash RMA startup."""
import json
import shutil
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import token_idle
else:
    import token_idle


def witness(path):
    return {v["name"]: int(v["data"][0], 2) if "data" in v else int(v["wave"][0])
            for v in json.loads(path.read_bytes())["signal"]}


class TokenIdle(unittest.TestCase):
    @unittest.skipUnless(shutil.which("yosys") and token_idle.FILELIST.exists(), "requires Earlgrey and Yosys/Slang")
    def test_no_writes_from_reset(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            token_idle.run(out)
            for port in ("sw", "tap"):
                for lane in range(4):
                    w = witness(out / f"{port}_{lane}.json")
                    self.assertEqual((w[port + "_we"], w[port + "_addr"], w["changed"]),
                                     (1, 0x14 + lane * 4, 1 << lane))
                cmd = witness(out / f"{port}_command.json")
                self.assertEqual((cmd[port + "_we"], cmd[port + "_addr"], cmd["command"]), (1, 0x10, 1))
            prior = witness(out / "prior.json")
            self.assertEqual(prior["ack"], 5)
            self.assertEqual((prior["request"], prior["ack_d"]), (5, 10))


if __name__ == "__main__":
    unittest.main()
