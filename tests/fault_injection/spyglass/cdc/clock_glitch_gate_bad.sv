module top(input logic clk_a, en, rst_n, x, output logic z);
  logic gclk;
  assign gclk = clk_a & en;            // combinational clock gate, no latch
  always_ff @(posedge gclk or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
