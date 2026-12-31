"""Exhaustively compare declared numeric fields at the two ends of each wire."""

import csv
import re
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def cases():
    with (HERE / "labels.csv").open() as f:
        for label in csv.DictReader(f):
            yield label["sink"], label["source"], label["received"], int(label["changed"])


def check():
    measures = []
    labels = {}
    for sink, source, received, changed in cases():
        field = re.sub(r"\bd\b", f"dut.{sink}.d", received)
        assert sink not in labels
        labels[sink] = changed
        # Assign separately, otherwise a mixed-signedness comparison
        # can promote both sides before we observe the two numbers.
        measures.append(f"""sent = dut.tx.{source};
        received = {field};
        if ($isunknown(sent) || $isunknown(received)) $fatal(1, "{sink} contains X/Z");
        $display("{sink} %0d %0d", sent, received);""")
    body = "\n        ".join(measures)
    tb = f"""module tb;
    integer sent, received;
    logic [4:0] i;
    top dut(i);
    initial for (integer n = 0; n < 32; n++) begin
        i = n[4:0];
        #1;
        {body}
    end
endmodule
"""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "tb.sv").write_text(tb)
        subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", HERE / "signed_ports.sv", "tb.sv"],
                       cwd=root, check=True)
        result = subprocess.check_output(["vvp", "sim"], cwd=root, text=True)
    observed = {name: [] for name in labels}
    for line in result.splitlines():
        name, a, b = line.split()
        observed[name].append((int(a), int(b)))
    for sink, rows in observed.items():
        assert len(rows) == 32, (sink, rows)
        diffs = [row for row in rows if row[0] != row[1]]
        assert len(diffs) == labels[sink], (sink, rows)
        print(sink, len(diffs), "changes", diffs[:1])


if __name__ == "__main__":
    check()
