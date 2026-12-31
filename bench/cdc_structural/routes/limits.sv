module top(input logic src_clk, dst_clk, data_i, mask_i, input logic [1:0] word_i,
           output logic feedback_q, clean_q, output logic [8192:0] wide_q);
    logic [1:0] word_q;
    logic tag_q;
    always_ff @(posedge src_clk) begin
        word_q <= word_i;
        tag_q <= data_i;
    end
    wire feedback;
    assign feedback = feedback ^ mask_i;
    wire [127:0] row = {64{word_q}};
    wire [8191:0] spread = {64{row}};
    wire [8192:0] combined = {spread, tag_q};
    always_ff @(posedge dst_clk) begin
        clean_q <= tag_q;
        feedback_q <= tag_q | feedback;
        wide_q <= combined;
    end
endmodule
