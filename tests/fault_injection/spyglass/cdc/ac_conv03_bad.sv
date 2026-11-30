module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, clk_c, rst_n, x, y, output logic z);
  logic xa, yc, xb, yb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  always_ff @(posedge clk_c or negedge rst_n) if (!rst_n) yc <= 1'b0; else yc <= y;
  sync2 u_x(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  sync2 u_y(.clk(clk_b), .rst_n, .d(yc), .q(yb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= xb | yb;
endmodule
