module top(input logic clk, input logic [3:0] a, output logic [3:0] y);
  logic [3:0] x;
  always_comb begin : blk
    logic [3:0] x;   // shadows module-level x
    x = a;
    y = x;
  end
  assign x = ~a;
endmodule
