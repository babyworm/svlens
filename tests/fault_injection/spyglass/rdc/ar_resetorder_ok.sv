module rdc_order(input logic clk, rst_a_n, rst_b_n, d, output logic q_b);
  logic q_a;
  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) q_a <= 1'b0; else q_a <= d;
  wire rst_dst_n = rst_b_n & rst_a_n; // dest always reset whenever source is reset
  always_ff @(posedge clk or negedge rst_dst_n) if (!rst_dst_n) q_b <= 1'b0; else q_b <= q_a;
endmodule
