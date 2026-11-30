module t_rst_data (input logic clk_a, input logic arst_n, input logic d, output logic q,
                   output logic y);
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) q <= 1'b0; else q <= d;
  assign y = q & arst_n;
endmodule
