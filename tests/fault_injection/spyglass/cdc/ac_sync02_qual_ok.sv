module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, vld_in, input logic [7:0] din, output logic [7:0] dout);
  logic [7:0] ra; logic va, vb;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin ra <= '0; va <= 1'b0; end
    else begin va <= vld_in; if (vld_in) ra <= din; end
  sync2 u_q(.clk(clk_b), .rst_n, .d(va), .q(vb));
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else if (vb) dout <= ra;
endmodule
