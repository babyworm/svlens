module t_rst_polarity (input logic clk_a, input logic rst, input logic d,
                       output logic q1, output logic q2);
  always_ff @(posedge clk_a or posedge rst)
    if (rst) q1 <= 1'b0; else q1 <= d;
  always_ff @(posedge clk_a or negedge rst)
    if (!rst) q2 <= 1'b0; else q2 <= q1;
endmodule
