module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, x, y, output logic z);
  logic xa, ya, r;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) {xa,ya} <= '0; else {xa,ya} <= {x,y};
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) r <= 1'b0; else r <= xa ^ ya;
  sync2 u_s(.clk(clk_b), .rst_n, .d(r), .q(z));
endmodule
