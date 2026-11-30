module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  always_comb o = i + 4'd5;
endmodule
