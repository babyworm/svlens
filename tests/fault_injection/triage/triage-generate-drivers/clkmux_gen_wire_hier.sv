module top(input logic clk_a, clk_b, sel, rst_n, input logic d, output logic q);
  if (1) begin : g_blk
    wire gclk = sel ? clk_a : clk_b;
  end
  always_ff @(posedge g_blk.gclk or negedge rst_n) if(!rst_n) q<=0; else q<=d;
endmodule
