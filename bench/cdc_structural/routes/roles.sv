// Two outer masked reads surround a data or select use of the same FF.
module top #(parameter int Rows = 32) (
    input logic src_clk, dst_clk, tag_i,
    input logic [1:0] word_i,
    output logic [256*Rows+3:0] first_q
);
    logic [1:0] word_q;
    logic tag_q;
    always_ff @(posedge src_clk) tag_q <= tag_i;
    always_ff @(posedge dst_clk) word_q <= word_i;

    wire [127:0] row = {64{word_q}};
    wire [128*Rows-1:0] spread = {Rows{row}};
    wire [3:0] field = {tag_q & 1'b0, tag_q ? word_q[1] : word_q[0], tag_q, tag_q & 1'b0};
    wire [256*Rows+3:0] combined = {spread, field, spread};
    always_ff @(posedge dst_clk) first_q <= combined;
endmodule
