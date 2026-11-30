module icg(input logic clk, en, output logic gclk);
  logic en_l;
  always_latch if (!clk) en_l = en;    // latch-based ICG
  assign gclk = clk & en_l;
endmodule
module top(input logic clk_a, en, rst_n, x, output logic z);
  logic gclk;
  icg u_icg(.clk(clk_a), .en, .gclk);
  always_ff @(posedge gclk or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
