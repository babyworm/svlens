"""Cross-check connection and CDC column labels at a pair of module ports."""

import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "cdc_structural/routes"))
from storage.orientation.check_orientation import selectors


def cases():
    """Yield the physical tx.q offset for each value of {bank, col}."""
    for case, (selector, columns) in selectors().items():
        for layout, dim in (("down", "[3:0]"), ("up", "[0:3]")):
            rtl = f"""module send(input logic [3:0] d, output logic [3:0] q);
    assign q = d;
endmodule
module sink(input logic d, output logic q);
    assign q = d;
endmodule
module top(input logic bank, col, input logic [3:0] d, output logic q);
    wire {dim} word;
    send tx(d, word);
    sink rx(word[{selector}], q);
endmodule
"""
            yield f"{layout}_{case}", rtl, tuple(c if layout == "down" else 3 - c for c in columns)


REPLAY = """
module tb;
    logic bank, col;
    logic [3:0] d;
    wire q;
    top dut(.*);
    initial begin
        for (int i = 0; i < 64; i++) begin
            {d, bank, col} = i;
            #1 $display("%b", q);
        end
    end
endmodule
"""


def verify(tmp):
    total = connected = 0
    for name, rtl, bits in cases():
        (tmp / "top.sv").write_text(rtl + REPLAY)
        subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", "top.sv"], cwd=tmp, check=True, timeout=10)
        observed = subprocess.check_output(["vvp", "sim"], cwd=tmp, text=True, timeout=10).splitlines()
        expected = [str(data >> bit & 1) for data in range(16) for bit in bits]
        if observed != expected:
            raise ValueError(f"{name}: port simulation differs from labels")
        connected += len(set(bits))
        total += len(expected)
    print(f"Verified {total} captures and {connected} active port bits")


if __name__ == "__main__":
    with TemporaryDirectory() as work:
        verify(Path(work))
