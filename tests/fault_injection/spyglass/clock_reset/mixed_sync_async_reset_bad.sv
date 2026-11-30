module t_rst_mixed (input logic clk_a, input logic arst_n, input logic srst,
                    input logic d, output logic q);
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) q <= 1'b0;
    else if (srst) q <= 1'b0; else q <= d;
endmodule
