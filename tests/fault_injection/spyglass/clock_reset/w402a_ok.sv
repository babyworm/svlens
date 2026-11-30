module t_rst_internal (input logic clk_a, input logic arst_n, input logic sw_rst,
                       input logic d, output logic q);
  logic sw_q;
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) sw_q <= 1'b0; else sw_q <= sw_rst;
  wire r_n = arst_n;
  always_ff @(posedge clk_a or negedge r_n)
    if (!r_n) q <= 1'b0; else q <= d;
endmodule
