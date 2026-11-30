module top(input logic clk_a, clk_b, sel, rst_n, x, output logic z);
  logic mclk;
  assign mclk = sel ? clk_b : clk_a;   // two clocks converge on a mux
  always_ff @(posedge mclk or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
