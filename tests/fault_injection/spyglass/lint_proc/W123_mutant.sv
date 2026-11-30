module top(input logic clk, output logic q);
  logic never_set;
  always_ff @(posedge clk) q <= never_set;
endmodule
