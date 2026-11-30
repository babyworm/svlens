module srst_x(input logic clk_a, clk_b, rst_n, sw, d, output logic q);
  logic srst_b, srst_a, s1;
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) srst_b <= 1'b1; else srst_b <= sw;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) begin s1 <= 1'b1; srst_a <= 1'b1; end else begin s1 <= srst_b; srst_a <= s1; end
  always_ff @(posedge clk_a) if (srst_a) q <= 1'b0; else q <= d;
endmodule
