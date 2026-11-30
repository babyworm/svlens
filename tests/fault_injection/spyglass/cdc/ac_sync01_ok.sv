module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, din, output logic dout);
  logic a;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) a <= 1'b0; else a <= din;
  sync2 u_s(.clk(clk_a), .rst_n, .d(a), .q(dout));
endmodule
