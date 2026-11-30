module top(input logic clk_a, input logic clk_b, input logic d, output logic q);
  wire gclk = clk_a ^ clk_b;   // two clocks converge in combinational logic
  always @(posedge gclk) q <= d;
endmodule
