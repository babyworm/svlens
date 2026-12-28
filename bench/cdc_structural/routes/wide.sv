// One output observes the second stage. A debug port may tap just the
// opposite end of the first stage. The middle bits have no consumers.
module top #(parameter int Rows = 64, parameter bit Shared = 1,
             parameter bit CopyHigh = 1, parameter bit Debug = 1)
            (input logic src_clk, dst_clk, data_i, tag_i, output logic q, output wire debug_o);
    localparam int High = Rows * 64;
    logic payload_q, tag_q;
    always_ff @(posedge src_clk) begin
        payload_q <= data_i;
        tag_q <= tag_i;
    end
    wire [63:0] row = {64{payload_q}};
    wire [High-1:0] spread = {Rows{row}};
    wire [High:0] combined = {spread, Shared ? payload_q : tag_q};
    logic [High:0] first_q;
    always_ff @(posedge dst_clk) begin
        first_q <= combined;
        q <= first_q[CopyHigh ? High : 0];
    end
    assign debug_o = Debug ? first_q[CopyHigh ? 0 : High] : 1'b0;
endmodule
