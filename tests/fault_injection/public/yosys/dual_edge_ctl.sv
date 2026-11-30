module top(input logic clk, d, output logic q);
  always @(posedge clk) q <= d;
endmodule
