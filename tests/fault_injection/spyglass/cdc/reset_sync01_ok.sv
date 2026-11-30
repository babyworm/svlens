module rst_sync(input logic clk, arst_n, output logic rst_n);
  logic m;
  always_ff @(posedge clk or negedge arst_n) if (!arst_n) {rst_n,m} <= 2'b0; else {rst_n,m} <= {m,1'b1};
endmodule
module top(input logic clk_a, rst_n, x, output logic z);
  logic rst_a_n;
  rst_sync u_rs(.clk(clk_a), .arst_n(rst_n), .rst_n(rst_a_n));
  always_ff @(posedge clk_a or negedge rst_a_n) if (!rst_a_n) z <= 1'b0; else z <= x;
endmodule
