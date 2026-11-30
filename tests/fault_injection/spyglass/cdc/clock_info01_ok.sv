module top(input logic clk_a, rst_n, x, output logic z);
  logic div;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) div <= 1'b0; else div <= ~div;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) z <= 1'b0; else if (div) z <= x; // clock enable
endmodule
