// SPDX-License-Identifier: MIT
// The cut drives only USB and IO. The receiver sees the generated clock.
module usb_divider(
    input logic usb_clk, sys_clk, sys_run,
    input logic usb_reset_n, sys_reset_n, vbus,
    input logic bus_reset, inactive, active, sof,
    output logic [2:0] stage2
);
    logic clk_int;
`ifdef EFFECTIVE
    assign clk_int = sys_clk;
`else
    logic [1:0] cnt;
    always_ff @(posedge sys_clk or negedge sys_reset_n) begin
        if (!sys_reset_n) begin cnt <= 0; clk_int <= 0; end
        else if (cnt >= 1) begin cnt <= 0; clk_int <= ~clk_int; end
        else cnt <= cnt + 1'b1;
    end
`endif
    wire root, leaf;
    if (`GATES >= 2) begin : root_gate
        logic enabled;
        always_latch if (!clk_int) enabled <= sys_run;
        assign root = clk_int & enabled;
    end else assign root = clk_int;
    if (`GATES >= 1) begin : leaf_gate
        logic enabled;
        always_latch if (!root) enabled <= sys_run;
        assign leaf = root & enabled;
    end else assign leaf = root;

    usb_startup u (.sys_clk(leaf), .*);
endmodule
