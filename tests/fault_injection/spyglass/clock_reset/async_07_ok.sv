module t_rst_testctl (input logic clk_a, input logic arst_n, input logic test_mode,
                      input logic d, output logic q);
  logic soft_n;
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) soft_n <= 1'b0; else soft_n <= d | soft_n;
  wire r_n = test_mode ? arst_n : soft_n;
  always_ff @(posedge clk_a or negedge r_n)
    if (!r_n) q <= 1'b0; else q <= d;
endmodule
