module t_derived_clk (input logic clk_a, input logic rst_n, input logic d, output logic q,
                      output logic en_o);
  logic div;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) div <= 1'b0; else div <= ~div;
  assign en_o = div;
  always_ff @(posedge clk_a or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
