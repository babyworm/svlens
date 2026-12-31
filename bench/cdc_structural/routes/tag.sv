module top(input logic src_clk, dst_clk, data_i, input logic [1:0] word_i,
           output logic second_q);
    logic [1:0] word_q;
    logic tag_q;
    logic [8192:0] first_q;
    always_ff @(posedge src_clk) tag_q <= data_i;
    always_ff @(posedge dst_clk) word_q <= word_i;
    wire [127:0] row = {64{word_q}};
    wire [8191:0] spread = {64{row}};
    wire [8192:0] combined = {spread, tag_q};
    always_ff @(posedge dst_clk) begin
        first_q <= combined;
        second_q <= first_q[8192];
    end
endmodule
