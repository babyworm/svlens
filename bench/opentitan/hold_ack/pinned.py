"""Build a control-only terminal cut from pinned OpenTitan RTL."""

import hashlib
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
STAGES = "u_prim_lc_sync_flash_rma_ack.gen_flops.u_prim_flop_2sync"


def prepare(out, root):
    hw = root / ".ot-src/hw/ip"
    prim = hw / "prim/rtl"
    generated = root / "filelists/generated/top_earlgrey"
    for row in (HERE / "sources.sha256").read_text().splitlines():
        expected, path = row.split()
        if hashlib.sha256((root / path).read_bytes()).hexdigest() != expected:
            raise ValueError(f"Unexpected source {path}")

    def lines(file, start, end):
        return "\n".join((hw / file).read_text().splitlines()[start - 1:end])

    def flash(start, end):
        return lines("flash_ctrl/rtl/flash_ctrl_lcmgr.sv", start, end)

    # Only the terminal state and acknowledgement equations enter this cut.
    # A simultaneous reset initializes the local interval at the final entry.
    rtl = f"""// Copyright lowRISC contributors.
// SPDX-License-Identifier: Apache-2.0
// Reduced control cut, including a local state initialization.
package lc_ctrl_pkg;
{lines("lc_ctrl/rtl/lc_ctrl_pkg.sv", 34, 40)}
endpackage

module ack_original #(parameter bit COMPLETE = 1, HEALTHY = 1) (
    input logic main_clk, io_clk, rst_n, output logic [1:0][3:0] copies
);
    localparam logic [3:0] StRmaWipe = 6, StRmaRsp = 7, StInvalid = 8;
    logic [3:0] state_d, state_q;
    wire [3:0] err_sts = HEALTHY ? lc_ctrl_pkg::On : lc_ctrl_pkg::Off;
{flash(107,107)}
    always_comb begin
{flash(289,290)}
        case (state_q)
            StRmaWipe: if (COMPLETE) begin
{flash(396,396)}
            end
{flash(407,407)}
{flash(409,414)}
{flash(417,417)}
{flash(419,423)}
    end
    always_ff @(posedge main_clk or negedge rst_n) begin
        if (!rst_n) begin
            state_q <= StRmaWipe;
{flash(126,126)}
        end else begin
{flash(129,130)}
        end
    end
    wire [3:0] rma_ack_o;
{flash(668,668)}
    wire clk_i = io_clk, rst_ni = rst_n;
    wire [3:0] lc_flash_rma_ack_i = rma_ack_o;
    wire [1:0][3:0] lc_flash_rma_ack;
{lines("lc_ctrl/rtl/lc_ctrl_fsm.sv", 104, 111)}
    assign copies = lc_flash_rma_ack;
endmodule
"""
    (out / "original.sv").write_text(rtl)
    return ["-DSYNTHESIS", "-I" + str(prim), str(out / "original.sv"), str(generated / "prim_buf.sv"),
            str(generated / "prim_flop.sv"), str(generated / "prim_flop_2sync.sv"),
            str(prim / "prim_lc_sync.sv")]


def check_chain(out, files):
    script = ("read_slang --top ack_original --single-unit --ignore-assertions " + " ".join(files)
              + "; prep -top ack_original -flatten; write_json net.json")
    subprocess.run(["yosys", "-q", "-m", "slang", "-p", script], cwd=out, check=True, timeout=30)
    top = json.loads((out / "net.json").read_text())["modules"]["ack_original"]
    bits = {name: wire["bits"] for name, wire in top["netnames"].items()}

    def flop(name, clk):
        ff, = (cell for cell in top["cells"].values() if cell["connections"].get("Q") == bits[name])
        pins, params = ff["connections"], ff["parameters"]
        if (ff["type"] != "$aldff" or pins["CLK"] != bits[clk] or pins["ALOAD"] != bits["rst_n"]
                or pins["AD"] != list(reversed("0101")) or not int(params["CLK_POLARITY"], 2)
                or int(params["ALOAD_POLARITY"], 2)):
            raise ValueError(f"Wrong clock or active-low reset-to-0101 on {name}")
        return pins["D"]

    first, second = (STAGES + f".u_sync_{index}.q_o" for index in (1, 2))
    flop("rma_ack_q", "main_clk")
    if (flop(first, "io_clk") != bits["rma_ack_q"] or flop(second, "io_clk") != bits[first]
            or bits["copies"] != bits[second] * 2):
        raise ValueError("Expected two copies of one direct two-FF chain")
