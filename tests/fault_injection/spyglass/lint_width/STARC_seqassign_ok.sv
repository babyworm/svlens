module top(input logic clk_a, input logic [7:0] d, output logic [5:0] q);
  always_ff @(posedge clk_a) q <= d[5:0];
endmodule
