module t_clk_conv (input logic clk_a, input logic clk_b, input logic rst_n,
                   input logic d, output logic q);
  wire ck = clk_a | clk_b;
  always_ff @(posedge ck or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
