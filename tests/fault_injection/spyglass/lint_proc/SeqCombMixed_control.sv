module top(input logic clk, input logic a, input logic b, output logic q, output logic y);
  always @(*) y = a & b;
  always @(posedge clk) q <= y;
endmodule
