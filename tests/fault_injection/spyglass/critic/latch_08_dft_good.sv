module top(input logic clk, input logic test_mode, input logic d, input logic ld, output logic q);
  logic en_r;
  always @(posedge clk) en_r <= ld;
  always_latch if (en_r | test_mode) q = d;
endmodule
