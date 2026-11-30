module top(input logic clk_a, input logic din, output logic q);
  always @(posedge clk_a) q <= din;
endmodule
