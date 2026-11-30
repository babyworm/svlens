module src_blk(input logic clk, rst_a_n, d, output logic q);
  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) q <= 1'b0; else q <= d;
endmodule
module rdc_cross(input logic clk, rst_a_n, rst_b_n, d, output logic q_b);
  logic q_a;
  src_blk u_src(.clk(clk), .rst_a_n(rst_a_n), .d(d), .q(q_a));
  always_ff @(posedge clk or negedge rst_b_n) if (!rst_b_n) q_b <= 1'b0; else q_b <= q_a;
endmodule
