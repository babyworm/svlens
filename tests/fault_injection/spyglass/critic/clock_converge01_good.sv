module top(input logic clk_a, input logic clk_b, input logic d, output logic q);
  wire gclk = clk_a;
  always @(posedge gclk) q <= d;
endmodule
