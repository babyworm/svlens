module top(input logic clk, input logic a, input logic b, input logic s, output logic q);
  always @(posedge clk) q <= s ? b : a;
endmodule
