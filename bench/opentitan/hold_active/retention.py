"""Check the pinned pinmux retention banks in active operation and on sleep entry."""

import argparse
import hashlib
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent
FILELIST = ROOT.parent / "filelists/top_earlgrey.f"


def extract(filelist):
    files = filelist.read_text().splitlines()
    sources = {}
    for line in (ROOT / "sources.sha256").read_text().splitlines():
        digest, suffix = line.split()
        (source,) = [Path(f) for f in files if f.endswith("/" + suffix)]
        data = source.read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected RTL in {suffix}")
        sources[source.name] = data.decode()

    rtl = sources["pinmux.sv"]
    sizes = re.findall(r"parameter int N[MD]ioPads = \d+", sources["pinmux_reg_pkg.sv"])
    wrapper = (ROOT / "retention.sv.in").read_text().replace("@SIZES@", ",\n  ".join(sizes))
    start = rtl.index("  assign sleep_trig =")
    end = rtl.index("\n  end\n", rtl.index("begin : p_sleep", start)) + len("\n  end")
    for pad in ("mio", "dio"):
        (guard,) = [s.strip() for s in rtl.splitlines() if f"assign {pad}_sleep_trig[k]" in s]
        free = guard.replace(f"reg2hw.{pad}_pad_sleep_en[k].q", f"{pad}_enable[k]")
        wrapper = wrapper.replace(f"@{pad.upper()}_GUARD@", free)
    return wrapper.replace("@SLEEP@", rtl[start:end])


def run_sat(out, rtl):
    out.mkdir(parents=True, exist_ok=True)
    witness = out / "entry.json"
    witness.unlink(missing_ok=True)
    (out / "retention.sv").write_text(rtl)
    with (out / "retention.log").open("w") as log:
        subprocess.run(
            ["yosys", "-Q", "-T", "-s", ROOT / "retention.ys"],
            cwd=out,
            stdout=log,
            stderr=subprocess.STDOUT,
            check=True,
        )
    if not witness.is_file():
        raise ValueError("Missing sleep-entry counterexample")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    run_sat(args.out, extract(FILELIST))
    print("Active edge blocked. Sleep-entry witness in", args.out / "entry.json")
