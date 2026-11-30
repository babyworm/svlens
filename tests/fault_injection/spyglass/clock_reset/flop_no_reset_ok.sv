module t_noreset (input logic clk_a, input logic arst_n, input logic d, output logic q1,
                  output logic q2);
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) q1 <= 1'b0; else q1 <= d;
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) q2 <= 1'b0; else q2 <= q1;
endmodule
