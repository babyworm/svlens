module top(input logic clk_a, clk_b, rst_n, input logic [7:0] din, output logic [7:0] dout);
  logic [7:0] ra;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) ra <= '0; else ra <= din;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) dout <= '0; else dout <= ra; // bus captured directly
endmodule
