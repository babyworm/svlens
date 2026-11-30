module src_a(input logic clk_a, rst_n, d, output logic q);
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
endmodule
module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= '0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, din, output logic dout);
  logic s;
  src_a u_src(.clk_a, .rst_n, .d(din), .q(s));
  sync2 u_dst(.clk(clk_b), .rst_n, .d(s), .q(dout));
endmodule
