"""Replay the real Ibex decoder on three CSR banks with and without LSU overlap."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
GUARD = HERE.parent / "hold_ibex_guard/guard.py"
FILES = HERE.parent / "filelists/top_earlgrey.f"
BINARY = os.environ.get("SVLENS") or shutil.which("svlens")
BANKS = ("mie", "mscratch", "dscratch0")


def yosys(work, *args):
    result = subprocess.run(
        ["yosys", "-Q", "-T", *args],
        cwd=work,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
        timeout=60,
    )
    if result.returncode:
        raise RuntimeError(result.stdout[-3000:])
    return result.stdout


def prepare(work):
    subprocess.run(
        [sys.executable, "-B", GUARD, "--output", work], check=True, timeout=300
    )
    decoder = json.loads((work / "decoder.json").read_bytes())["modules"]["decoder"]
    bits = decoder["ports"]["controls"]["bits"]
    if not any(
        c["type"] == "$buf" and c["connections"]["A"] == bits[1:33]
        for c in decoder["cells"].values()
    ):
        raise ValueError("Decoder instruction input moved")
    yosys(work, "-s", str(HERE / "decoder.ys"))
    # The guard extractor already checked the CSR source hash.
    (csr,) = [
        Path(f) for f in FILES.read_text().splitlines() if f.endswith("/ibex_csr.sv")
    ]
    source = (
        csr.read_text()
        .replace('`include "prim_assert.sv"', "")
        .replace("`ASSERT_KNOWN(IbexCSREnValid, wr_en_i)", "")
    )
    return source + (HERE / "cut.sv").read_text() + (work / "decoder.sv").read_text()


@unittest.skipUnless(
    FILES.exists() and shutil.which("yosys"), "needs OpenTitan and Yosys/Slang"
)
class ReplayTest(unittest.TestCase):
    def test_csr_capture(self):
        if not BINARY:
            self.fail("pass the svlens binary as the first argument or set SVLENS")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            source = prepare(out)
            self.assertEqual(source.count("lsu_req_dec = ld;"), 1)
            for overlap in (False, True):
                work = out / ("real_overlap" if overlap else "real_decoder")
                work.mkdir()
                rtl = (
                    source.replace(
                        "lsu_req_dec = ld;", "lsu_req_dec = ld | csr_access_o;"
                    )
                    if overlap
                    else source
                )
                (work / "dut.sv").write_text(rtl)
                text = yosys(work, "-s", str(HERE / "capture.ys"))
                answer = "model found:" if overlap else "no model found."
                self.assertEqual(
                    text.count("SAT solving finished - " + answer), len(BANKS)
                )
                run = subprocess.run(
                    [
                        Path(BINARY).resolve(),
                        "cdc",
                        "--strict",
                        "--top",
                        "ibex_cut",
                        "--sdc",
                        HERE / "clocks.sdc",
                        "dut.sv",
                        "--format",
                        "json",
                        "-q",
                        "-o",
                        ".",
                    ],
                    cwd=work,
                    capture_output=True,
                    text=True,
                    check=False,
                    timeout=60,
                )
                rows = json.loads((work / "cdc_report.json").read_bytes())["crossings"]
                self.assertCountEqual(
                    [r["dest"] for r in rows],
                    [f"ibex_cut.u_{bank}_csr.rdata_q" for bank in BANKS],
                )
                for r in rows:
                    with self.subTest(case=work.name, dest=r["dest"]):
                        self.assertEqual(r["source"], "ibex_cut.sender_q")
                        self.assertEqual(r["rule"], "Ac_cdc01")
                        self.assertEqual(r["relationship"], "asynchronous")
                        self.assertFalse(r.get("declaration"))
                        h = r["hold_check"]
                        self.assertEqual(
                            h["status"], "violated" if overlap else "proven"
                        )
                        self.assertEqual(
                            r["category"], "VIOLATION" if overlap else "INFO"
                        )
                        if overlap:
                            self.assertTrue(h["trace"])
                        else:
                            self.assertIn(
                                "through an enabled path at this edge", h["reason"]
                            )
                with self.subTest(case=work.name):
                    self.assertEqual(
                        run.returncode, len(BANKS) if overlap else 0, run.stderr
                    )


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = sys.argv.pop(1)
    unittest.main()
