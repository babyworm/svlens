module cdc_path_filter(input wire din, enable, output wire dout);
    wire gated;
    assign gated = din & enable;
    assign dout = gated;
endmodule

// Both FFs are in the parent. The path enters and leaves a combinational child.
module cdc_path_hierarchy(
    input logic src_clk, dst_clk, data_i, enable_i,
    output logic capture_q
);
    logic payload_q;
    wire filtered;
    always_ff @(posedge src_clk) payload_q <= data_i;
    cdc_path_filter u_filter(.din(payload_q), .enable(enable_i), .dout(filtered));
    always_ff @(posedge dst_clk) capture_q <= filtered;
endmodule
