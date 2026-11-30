module srst_x(input logic clk_a, clk_b, rst_n, sw, d, output logic q);
  logic srst_b, srst_a;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) srst_b <= 1'b1; else srst_b <= sw;
  assign srst_a = srst_b;
  always_ff @(posedge clk_a) if (srst_a) q <= 1'b0; else q <= d;
endmodule
