module top(input logic clk_a, rst_n, x, output logic za, zb);
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) za <= 1'b0; else za <= x;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) zb <= 1'b0; else zb <= x;
endmodule
