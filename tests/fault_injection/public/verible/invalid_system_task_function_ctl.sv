module top(input logic clk, output logic [31:0] r);
  always_ff @(posedge clk) r <= $urandom;
endmodule
