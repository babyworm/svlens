module t_rdc (input logic clk_a, input logic rst_a_n, input logic rst_b_n,
              input logic d, output logic qb);
  logic qa;
  always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) qa <= 1'b0; else qa <= d;
  always_ff @(posedge clk_a or negedge rst_a_n)
    if (!rst_a_n) qb <= 1'b0; else qb <= qa;
endmodule
