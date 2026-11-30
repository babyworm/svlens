module top(input logic clk, a, b, output reg q);
  always @(posedge clk) q <= a;
  always @(posedge clk) q <= b;
endmodule
