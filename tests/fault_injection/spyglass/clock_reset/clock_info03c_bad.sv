module t_clk_as_data (input logic clk_a, input logic rst_n, input logic d, output logic q);
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d ^ clk_a;
endmodule
