module rst_comb(input logic clk, rst_n, en, d, output logic q);
  wire r_n = rst_n & en;
  always_ff @(posedge clk or negedge r_n) if (!r_n) q <= 1'b0; else q <= d;
endmodule
