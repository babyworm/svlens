module top(input logic clk, d, output logic q);
  always @(posedge clk or negedge clk) q <= d;
endmodule
