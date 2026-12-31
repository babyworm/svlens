"""Check packed overlap labels using four-state simulation of all input combinations."""

import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def verify():
    labels = json.loads((ROOT / "labels.json").read_text())
    names = ", ".join("dut." + name for name in labels)
    formats = " ".join(["%b"] * len(labels))
    tb = f"""
module tb;
    logic clk, sel;
    logic [3:0] a, b;
    top dut(.*);
    initial for (int k = 0; k < 512; ++k) begin
        {{sel,a,b}} = k;
        #1;
        $display("{formats}", {names});
    end
endmodule
"""
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "tb.sv").write_text(tb)
        subprocess.run(
            [
                "iverilog",
                "-g2012",
                "-s",
                "tb",
                "-o",
                "sim",
                ROOT / "packed.sv",
                "tb.sv",
            ],
            cwd=tmp,
            check=True,
            timeout=30,
        )
        rows = subprocess.check_output(
            ["vvp", "sim"], cwd=tmp, text=True, timeout=30
        ).splitlines()
    assert len(rows) == 512
    for name, words in zip(
        labels, zip(*(row.split() for row in rows), strict=True), strict=True
    ):
        assert all(len(w) == 8 and set(w) <= {"0", "1", "x"} for w in words)
        span = labels[name]
        expected = set(range(span[0], span[1] + 1)) if span else set()
        for lane in range(8):
            values = [w[7 - lane] for w in words]
            # On each intended collision the two sources are independent bits.
            assert values.count("x") == (256 if lane in expected else 0), (name, lane)
            assert {"0", "1"} <= set(values), (name, lane)
    print(f"Verified {len(labels)} packed nets across all {len(rows)} inputs")


if __name__ == "__main__":
    verify()
