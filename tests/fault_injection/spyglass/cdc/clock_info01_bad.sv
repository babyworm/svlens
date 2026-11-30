module top(input logic clk_a, rst_n, x, output logic z);
  logic div;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) div <= 1'b0; else div <= ~div;
  // flop output used as clock: derived clock must be inferred / declared
  always_ff @(posedge div or negedge rst_n) if (!rst_n) z <= 1'b0; else z <= x;
endmodule
