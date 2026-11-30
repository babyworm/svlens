module src_blk(input logic clk, rst_a_n, d, output logic q, output logic vld);
  always_ff @(posedge clk or negedge rst_a_n) if (!rst_a_n) begin q <= 1'b0; vld <= 1'b0; end else begin q <= d; vld <= 1'b1; end
endmodule
module rdc_cross(input logic clk, rst_a_n, rst_b_n, d, output logic q_b);
  logic q_a, vld_a;
  src_blk u_src(.clk(clk), .rst_a_n(rst_a_n), .d(d), .q(q_a), .vld(vld_a));
  // isolation: destination only captures when source domain is out of reset
  always_ff @(posedge clk or negedge rst_b_n) if (!rst_b_n) q_b <= 1'b0; else if (vld_a) q_b <= q_a;
endmodule
