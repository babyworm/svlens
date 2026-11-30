module top(input logic clk, input logic d, output logic q);
  logic spare;
  always_ff @(posedge clk) q <= d;
endmodule
