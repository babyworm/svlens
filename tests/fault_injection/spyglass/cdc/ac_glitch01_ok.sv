module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, x, en, output logic z);
  logic xa, eb, xb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xa <= 1'b0; else xa <= x;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) eb <= 1'b0; else eb <= en;
  sync2 u_s(.clk(clk_b), .rst_n, .d(xa), .q(xb));
  assign z = xb & eb;
endmodule
