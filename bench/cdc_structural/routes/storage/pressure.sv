module top #(parameter int Groups = 64) (
    input logic src_clk, dst_clk, addr,
    input logic [1:0] din,
    input logic [3:0] en,
    output logic [1:0][128*Groups-1:0] mem);
    logic [1:0] src;
    logic idx;
    logic [3:0] check;
    always_ff @(posedge src_clk) begin
        src <= din;
        idx <= addr;
        check <= en;
    end
    wire [127:0] group_bits = {64{src}};
    wire [128*Groups-1:0] words = {Groups{group_bits}};
    always_ff @(posedge dst_clk)
        if ((|check) ^ src[0]) mem[idx] <= words;
endmodule
