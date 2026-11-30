module top(input logic clk, input logic d, output logic q);
  always @(posedge 1'b1) q <= d;
endmodule
