"""Exhaustively test the receiving pins using Icarus Verilog."""
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def simulate(tb, *rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "tb.sv").write_text(tb)
        subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", "sim", *rtl, "tb.sv"],
                       check=True, cwd=tmp, timeout=30)
        return subprocess.check_output(["vvp", "sim"], cwd=tmp, text=True, timeout=30).splitlines()


def verify_uart(rtl):
    # Compile only the original type declarations and parity expression.
    # A one-hot sweep identifies the field position independently of svlens.
    package = (rtl / "uart_reg_pkg.sv").read_text()
    decls, end, _ = package.partition("} uart_reg2hw_t;")
    core = (rtl / "uart_core.sv").read_text()
    expr, = re.findall(r"^\s*\.wr_parity\s*\((.+)\),", core, re.MULTILINE)
    assert end
    rows = simulate(f"""
{decls}{end}
endpackage
module tb;
    import uart_reg_pkg::*;
    uart_reg2hw_t reg2hw;
    logic [7:0] tx_fifo_data;
    wire parity = {expr};
    initial for (int n = 0; n < $bits(reg2hw) + 8; n++) begin
        {{reg2hw, tx_fifo_data}} = 135'b1 << n;
        #1;
        $display("%b", parity);
    end
endmodule
""")
    assert len(rows) == 135 and set(rows) == {"0", "1"}
    assert [i for i, bit in enumerate(rows) if bit == "1"] == [*range(8), 8 + 86]
    print("OpenTitan parity responds to TX bits 0 through 7 and reg2hw bit 86")


def verify():
    root = Path(__file__).resolve().parent
    labels = json.loads((root / "labels.json").read_text())
    pins = ", ".join(f"dut.u_{name}.i" for name in labels)
    tb = f"""
module tb;
    logic [9:0] inputs;
    parity_pins dut(.d(inputs[7:0]), .m(inputs[9:8]));
    initial for (int n = 0; n < 1024; n++) begin
        inputs = n;
        #1;
        $display("%b", {{{pins}}});
    end
endmodule
"""
    rows = simulate(tb, root / "parity.sv")
    assert len(rows) == 1024 and all(len(row) == len(labels) and set(row) <= {"0", "1"} for row in rows)
    for n, row in enumerate(rows):
        parity = str(((n & 255).bit_count() ^ (n >> 9)) & 1)
        assert row[:2] == parity * 2, (n, row)
    count = 0
    for i, (pin, label) in enumerate(labels.items()):
        for key, offset, width in (("tx", 0, 8), ("cfg", 8, 2)):
            bits = [b for b in range(width)
                    if any(row[i] != rows[n ^ (1 << (offset + b))][i] for n, row in enumerate(rows))]
            assert bits == label[key], (pin, key, bits)
            count += len(bits)
    print(f"{len(labels)} pins, {len(rows)} binary inputs, {count} dependencies, {len(labels)*10-count} absent")


if __name__ == "__main__":
    verify()
    if len(sys.argv) > 1:
        verify_uart(Path(sys.argv[1]))
