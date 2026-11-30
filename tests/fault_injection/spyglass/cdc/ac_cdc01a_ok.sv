module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, ev, output logic ev_b);
  logic ta, tb, tb_q;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ta <= 1'b0; else if (ev) ta <= ~ta; // toggle
  sync2 u_s(.clk(clk_b), .rst_n, .d(ta), .q(tb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) tb_q <= 1'b0; else tb_q <= tb;
  assign ev_b = tb ^ tb_q;
endmodule
