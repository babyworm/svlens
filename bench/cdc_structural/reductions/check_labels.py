"""Check the full truth table of the capture FFs without using svlens."""

import csv
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUTPUTS = ("lo_any", "hi_any", "lo_all", "hi_all", "lo_odd", "hi_odd", "blocked", "both")


def check():
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(["verilator", "--binary", "--timing", "--top", "replay", "--Mdir", tmp,
                        "lanes.sv", "replay.sv"], cwd=HERE, check=True, timeout=120)
        log = subprocess.check_output([Path(tmp, "Vreplay")], text=True, timeout=10)
    samples = [line.split() for line in log.splitlines() if line.startswith("sample ")]
    assert len(samples) == 16
    table = {int(n): data for _, n, data in samples}
    assert set(table) == set(range(16))
    assert all(len(row) == len(OUTPUTS) and set(row) <= {"0", "1"} for row in table.values())
    with (HERE / "labels.csv").open() as file:
        labels = list(csv.DictReader(file))
    assert tuple(row["capture"] for row in labels) == OUTPUTS
    for i, row in enumerate(labels):
        for launch, mask in (("lo_q", 3), ("hi_q", 12)):
            live = any(table[n][i] != table[n ^ flip][i] for n in table for flip in (1, 2, 4, 8) if flip & mask)
            assert str(int(live)) == row[launch], (row, launch, live)
    print("Verified 16 FF pairs over all 16 launch values.")


if __name__ == "__main__":
    check()
