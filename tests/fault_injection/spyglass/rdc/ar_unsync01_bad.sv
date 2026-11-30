module rst_unsync(input logic clk_a, rst_n, d, output logic q);
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
endmodule
