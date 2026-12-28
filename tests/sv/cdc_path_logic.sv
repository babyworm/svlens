// The payload and select reach the same unsynchronized capture through different paths.
module cdc_path_logic(
    input logic src_clk, sel_clk, dst_clk, data_i, select_i, mask_i, fallback_i,
    output logic capture_q
);
    logic payload_q, select_q;
    wire forwarded, masked, chosen;
    always_ff @(posedge src_clk) payload_q <= data_i;
    always_ff @(posedge sel_clk) select_q <= select_i;
    assign forwarded = payload_q;
    assign masked = forwarded & mask_i;
    assign chosen = select_q ? masked : fallback_i;
    always_ff @(posedge dst_clk) capture_q <= chosen;
endmodule
