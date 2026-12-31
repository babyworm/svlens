// Cut the CSR bank at its stored value and the SPI side at the load inputs.
module top(
    input logic src_clk, dst_clk, rst_ni, cmd_7th,
    input logic [255:0] cfg_i,
    input logic [7:0] opcode_d,
    output logic [255:0] cfg_q,
    output logic [1:0] cmd_filter
);
    always_ff @(posedge src_clk or negedge rst_ni)
        if (!rst_ni) cfg_q <= '0;
        else cfg_q <= cfg_i;

    always_ff @(posedge dst_clk or negedge rst_ni)
        if (!rst_ni) cmd_filter <= '0;
        else if (cmd_7th) cmd_filter <= cfg_q[{opcode_d[6:0], 1'b0} +: 2];
endmodule
