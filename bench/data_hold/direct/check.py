"""Check known changes and one-cycle-short controls on the unmodified DUT."""
import csv
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def windows():
    with (HERE / "expected.csv").open() as stream:
        for row in csv.DictReader(stream):
            yield int(row["wait"]), int(row["change"]), int(row["capture"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        for wait, change, capture in windows():
            exe = Path(tmp, "replay")
            subprocess.run(["iverilog", "-g2012", "-s", "replay", "-o", exe,
                            f"-Preplay.Wait={wait}", "late.sv", "replay.sv"], cwd=HERE, check=True)
            actual = subprocess.check_output(["vvp", exe], text=True, timeout=5).strip()
            if actual != f"change {change} capture {capture}":
                raise ValueError(f"Unexpected result at Wait={wait}: {actual}")
            print(actual)
