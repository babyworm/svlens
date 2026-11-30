module rst_sync(input logic clk, arst_n, output logic rst_n);
  logic m;
  always_ff @(posedge clk or negedge arst_n) if (!arst_n) {rst_n,m} <= 2'b0; else {rst_n,m} <= {m,1'b1};
endmodule
module top(input logic clk_a, clk_b, rst_n, x, output logic za, zb);
  logic rst_a_n, rst_b_n;
  rst_sync u_ra(.clk(clk_a), .arst_n(rst_n), .rst_n(rst_a_n));
  rst_sync u_rb(.clk(clk_b), .arst_n(rst_n), .rst_n(rst_b_n));
  always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) za <= 1'b0; else za <= x;
  always_ff @(posedge clk_b or negedge rst_b_n) if (!rst_b_n) zb <= 1'b0; else zb <= x;
endmodule
