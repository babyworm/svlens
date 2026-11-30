module top(input logic clk, a, b, output wire y);
  reg q;
  always @(posedge clk) q <= a;
  assign y = q;
  assign y = b;
endmodule
