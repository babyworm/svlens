module t_both_edges (input logic clk_a, input logic rst_n, input logic d,
                     output logic q1, output logic q2);
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) q1 <= 1'b0; else q1 <= d;
  always_ff @(negedge clk_a or negedge rst_n)
    if (!rst_n) q2 <= 1'b0; else q2 <= q1;
endmodule
