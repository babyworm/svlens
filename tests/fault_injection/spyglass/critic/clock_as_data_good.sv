module top(input logic clk_a, input logic en, input logic d, output logic q);
  logic dd;
  assign dd = d & en;
  always @(posedge clk_a) q <= dd;
endmodule
