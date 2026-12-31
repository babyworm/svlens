// One FF pair has a data path and a shorter path to the same MUX's select.
module cdc_path_mixed(
    input logic src_clk, dst_clk, mask_i, enable_i, fallback_i,
    input logic [1:0] payload_i,
    output logic capture_q
);
    logic [1:0] payload_q;
    wire data_branch, masked, control_branch, chosen;
    always_ff @(posedge src_clk) payload_q <= payload_i;
    assign data_branch = payload_q[0];
    assign masked = data_branch & mask_i;
    assign control_branch = payload_q[1] | enable_i;
    assign chosen = control_branch ? masked : fallback_i;
    always_ff @(posedge dst_clk) capture_q <= chosen;
endmodule
