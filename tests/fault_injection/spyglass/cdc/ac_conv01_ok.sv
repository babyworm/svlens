module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, x, y, output logic z);
  logic xya, zb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) xya <= 1'b0; else xya <= x & y; // combine in source
  sync2 u_xy(.clk(clk_b), .rst_n, .d(xya), .q(zb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= zb;
endmodule
