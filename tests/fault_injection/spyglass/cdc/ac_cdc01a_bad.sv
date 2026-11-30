module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, ev, output logic ev_b);
  logic pa;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) pa <= 1'b0; else pa <= ev; // 1-cycle pulse @ fast clk
  sync2 u_s(.clk(clk_b), .rst_n, .d(pa), .q(ev_b));
endmodule
