module top(input logic src_clk, dst_clk, data_i, input logic [1:0] word_i,
           output logic reduce0_q, reduce1_q, reduce2_q, select0_q, select1_q, same_q,
           output logic [8191:0] slices_q, overlap_q);
    logic [1:0] word_q;
    logic tag_q;
    always_ff @(posedge src_clk) begin
        word_q <= word_i;
        tag_q <= data_i;
    end
    wire [127:0] row = {64{word_q}};
    wire [8191:0] spread = {64{row}};
    wire any_bit = |spread;
    always_ff @(posedge dst_clk) begin
        reduce0_q <= (|spread) | tag_q;
        reduce1_q <= tag_q | (|spread);
        reduce2_q <= any_bit | tag_q;
        select0_q <= spread[8191] | tag_q;
        select1_q <= tag_q | spread[0];
        slices_q <= {spread[8191:4096], spread[4095:0]};
        overlap_q <= spread | spread;
        same_q <= (|spread) | (|spread);
    end
endmodule
