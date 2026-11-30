module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, x, y, output logic z);
  logic va, vb, vr;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) va <= 1'b0; else va <= x ^ y;
  sync2 u_v(.clk(clk_b), .rst_n, .d(va), .q(vb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) vr <= 1'b0; else vr <= ~vb;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= vr;
endmodule
