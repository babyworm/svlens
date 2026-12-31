module top(input logic src_clk, dst_clk, tag_i,
           input logic [2:0] din, input logic [12:0] pick, output logic q);
    logic [2:0] src;
    logic tag;
    always_ff @(posedge src_clk) begin
        src <= din;
        tag <= tag_i;
    end

    wire [127:0] row = {32{{src[0], (&src[1:0]), src[1], src[0]}}};
    wire [4096:0] bus = {{32{row}}, tag};
    always_ff @(posedge dst_clk) q <= bus[pick] ? 1'b1 : 1'b0;
endmodule
