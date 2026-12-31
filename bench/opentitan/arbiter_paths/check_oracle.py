"""Prove all 36 arbitration labels against pinned OpenTitan RTL using Yosys SAT."""

import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from arbiter_score import grade, labels

HERE = Path(__file__).resolve().parent


def stage(checkout, tmp):
    units = []
    for line in (HERE / "sources.sha256").read_text().splitlines():
        digest, relative = line.split()
        path = checkout / relative
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected OpenTitan source {path}")
        (tmp / path.name).write_bytes(data)
        if not path.name.startswith("prim_assert"):
            units.append(path.name)
    shutil.copy(HERE / "probe.sv", tmp)
    return ["-DSYNTHESIS", "-I.", *units, "probe.sv"]


def question(src, dst, warm, mode="-verify"):
    # The two designs share their entire history through step 2.
    history = "" if warm is None else f"-set-at 2 valid {warm} -set-at 3 valid {1 << dst}"
    return (
        "sat -seq 3 -set-at 1 rst_ni 0 -set-at 2 rst_ni 1 -set-at 3 rst_ni 1 "
        "-set-at 1 valid 0 -set-at 1 flip 0 -set-at 2 flip 0 "
        f"-set-at 3 flip {1 << src} {history} -prove-skip 2 "
        f"-prove delta[{dst}] {int(warm is not None)} {mode}"
    )


def prove(tmp, sources, yosys):
    table = labels()
    miter = (HERE / "compare.sv").read_text()
    prefix = f"read_slang --top changed {' '.join(sources)} compare.sv\nprep -top changed -flatten\nasync2sync\nopt\n"

    def run(rtl, checks):
        (tmp / "compare.sv").write_text(rtl)
        (tmp / "check.ys").write_text(prefix + "\n".join(checks) + "\n")
        subprocess.run([yosys, "-q", "-m", "slang", "-s", "check.ys"], check=True, cwd=tmp, timeout=60)

    run(miter, [question(i, j, warm) for (i, j), warm in table.items()])
    # Suppress the perturbation, then leak it to the other bus. The
    # corresponding positive and negative claims must both fail.
    for dst, replacement in ((2, "valid"), (5, "valid ^ flip ^ (flip << 3)")):
        run(miter.replace("valid ^ flip", replacement), [question(0, dst, table[0, dst], "-falsify")])


def executable(name):
    path = shutil.which(name)
    if path is None:
        raise FileNotFoundError(name)
    return str(Path(path).absolute())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="Root of the pinned OpenTitan tree")
    parser.add_argument("--yosys", default="yosys")
    parser.add_argument("--svlens", help="Also score this executable on the small probe")
    parser.add_argument("--output", type=Path, help="Save the optional svlens report")
    args = parser.parse_args()
    if args.output and not args.svlens:
        parser.error("--output requires --svlens")
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        sources = stage(args.checkout, tmp)
        prove(tmp, sources, executable(args.yosys))
        print("Verified 36 request/ready pairs and two RTL mutations")
        if args.svlens:
            cmd = [
                executable(args.svlens),
                "conn",
                "--single-unit",
                "--top",
                "probe",
                *sources,
                "--format",
                "json",
                "-o",
                "report",
            ]
            proc = subprocess.run(cmd, check=False, cwd=tmp, timeout=60, capture_output=True, text=True)
            report = tmp / "report/connect_report.json"
            if proc.returncode not in range(255) or not report.is_file():
                raise RuntimeError(proc.stdout + proc.stderr)
            data = json.loads(report.read_text())
            if data["summary"]["errors"]:
                raise ValueError("Probe has analysis errors")
            print(json.dumps(grade(data)))
            if args.output:
                shutil.copy(report, args.output)
