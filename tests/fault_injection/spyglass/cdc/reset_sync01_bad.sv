module top(input logic clk_a, rst_n, x, output logic z);
  // primary async reset deasserted with no synchronizer
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
