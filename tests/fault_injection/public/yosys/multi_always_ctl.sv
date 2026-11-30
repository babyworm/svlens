module top(input logic clk, a, b, output reg q);
  always @(posedge clk) q <= a | b;
endmodule
