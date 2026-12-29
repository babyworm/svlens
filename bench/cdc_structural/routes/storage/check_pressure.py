"""Replay complete two-word writes across the route sampling boundary."""

import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def cases():
    template = (HERE / "pressure.sv").read_text()
    for n in (63, 64, 65):
        yield n, template.replace("Groups = 64", f"Groups = {n}")


REPLAY = """
module replay;
    localparam integer W = 128*GROUPS;
    logic src_clk = 0, dst_clk = 0, addr;
    logic [1:0] din;
    logic [3:0] en;
    wire [2*W-1:0] mem;
    logic [2*W-1:0] expected;
    top dut(.*);
    initial begin
        for (integer i = 0; i < 256; i++) begin
            {addr, en, din} = i[6:0];
            #1 src_clk = 1;
            #1 src_clk = 0;
            expected = {W{i[7],!i[7]}};
            dut.mem = expected;
            if ((en != 0) != din[0]) begin
                if (addr) expected[2*W-1:W] = {(W/2){din}};
                else      expected[W-1:0] = {(W/2){din}};
            end
            #1 dst_clk = 1;
            #1 dst_clk = 0;
            if (expected !== mem) $fatal(1, "word mismatch %0d", i);
        end
        $display("PASS");
    end
endmodule
"""


def verify(n, rtl):
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, "top.sv").write_text(rtl + REPLAY.replace("GROUPS", str(n)))
        subprocess.run(["iverilog", "-g2012", "-s", "replay", "-o", "run", "top.sv"],
                       cwd=tmp, check=True, timeout=30)
        log = subprocess.check_output(["vvp", "run"], cwd=tmp, text=True, timeout=30)
        if log.strip() != "PASS":
            raise ValueError(f"Unexpected outcome for {n} groups")


if __name__ == "__main__":
    for count, design in cases():
        verify(count, design)
        print(f"{count*64} copies per word, 256 captures")
