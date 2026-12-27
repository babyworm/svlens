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
            self.check_projection(out)

    def check_projection(self, out):
        self.assertEqual((out / "prove.log").read_text().count("no model found: SUCCESS!"), 5)
        for port, other in (("sw", "tap"), ("tap", "sw")):
            w = witness(out / f"{port}_dispatch.json")
            self.assertEqual((w[port + "_we"], w[other + "_we"], w["command"]), (1, 0, 1))
            self.assertEqual((w["fsm"], w["projected"], w["projected_d"]), (0xF6BC, 1, 0))
        msb = witness(out / "msb_only.json")
        self.assertEqual((msb["fsm"], msb["fsm_d"] >> 15), (0xCEC9, 0))
        low = witness(out / "low_only.json")
        self.assertEqual((low["fsm"], low["request"], low["request_d"]), (0x6EB0, 5, 10))
        stale = witness(out / "prior_request.json")
        self.assertEqual((stale["request"], stale["first"], stale["first_d"]), (10, 5, 10))
        pending = witness(out / "prior_stage.json")
        self.assertEqual((pending["request"], pending["second"], pending["state"], pending["state_d"]),
                         (5, 10, 4, 5))
        for path in out.glob("*.json"):
            if path.name != "dut.json":
                self.assertTrue(witness(path).keys().isdisjoint({"token", "token_d", "free", "sw_wdata", "tap_wdata"}))


if __name__ == "__main__":
    unittest.main()
