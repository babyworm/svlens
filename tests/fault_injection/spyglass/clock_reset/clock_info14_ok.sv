module t_unconstrained_clk (input logic clk_a, input logic clk_b, input logic rst_n,
                            input logic d, output logic qa, output logic qb);
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) qa <= 1'b0; else qa <= d;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) qb <= 1'b0; else qb <= d;
endmodule
