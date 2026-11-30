module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, x, output logic p, q);
  logic xa, xb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  sync2 u_s0(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  assign p = xb;
  assign q = xb;
endmodule
