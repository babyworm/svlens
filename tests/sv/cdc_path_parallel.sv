// The disabled arm is listed first to catch a trace that follows syntax alone.
module cdc_path_parallel(
    input logic src_clk, dst_clk, data_i, left_en, right_en,
    output logic capture_q
);
    logic payload_q;
    wire disabled, left_branch, right_branch, combined;
    always_ff @(posedge src_clk) payload_q <= data_i;
    assign disabled = payload_q;
    assign left_branch = payload_q & left_en;
    assign right_branch = payload_q & right_en;
    assign combined = 1'b0 ? disabled : (left_branch | right_branch);
    always_ff @(posedge dst_clk) capture_q <= combined;
endmodule
