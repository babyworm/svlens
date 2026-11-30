module t_rst_1stage (input logic clk_a, input logic arst_n, input logic d, output logic q);
  logic s1, s2, r_n;
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) begin s1 <= 1'b0; s2 <= 1'b0; end
    else begin s1 <= 1'b1; s2 <= s1; end
  assign r_n = s1;
  always_ff @(posedge clk_a or negedge r_n)
    if (!r_n) q <= 1'b0; else q <= d;
endmodule
