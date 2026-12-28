// Both launches reach the same suffix. Only first_q has a second live branch.
module cdc_path_shared(
    input logic src_clk, dst_clk, first_i, second_i, enable_i,
    output logic capture_q
);
    logic first_q, second_q;
    always_ff @(posedge src_clk) first_q <= first_i;
    always_ff @(posedge src_clk) second_q <= second_i;
    wire shared_input = first_q | second_q;
    wire extra = first_q & enable_i;
    wire combined = shared_input ^ extra;
    wire forwarded = combined;
    always_ff @(posedge dst_clk) capture_q <= forwarded;
endmodule
