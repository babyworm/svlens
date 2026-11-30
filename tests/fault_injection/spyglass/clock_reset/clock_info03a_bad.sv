module t_clk_const (input logic clk_a, input logic rst_n, input logic d, output logic q);
  wire ck = 1'b0;
  always_ff @(posedge ck or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
