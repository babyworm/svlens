module t_rst_comb (input logic clk_a, input logic arst_n, input logic sw_rst,
                   input logic d, output logic q);
  wire r_n = arst_n & ~sw_rst;
  always_ff @(posedge clk_a or negedge r_n)
    if (!r_n) q <= 1'b0; else q <= d;
endmodule
