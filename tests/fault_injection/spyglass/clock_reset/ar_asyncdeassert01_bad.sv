module rst_sync (input logic clk, input logic arst_n, output logic srst_n);
  logic s1, s2;
  always_ff @(posedge clk or negedge arst_n)
    if (!arst_n) begin s1 <= 1'b0; s2 <= 1'b0; end
    else begin s1 <= 1'b1; s2 <= s1; end
  assign srst_n = s2;
endmodule

module t_rst_asyncdeassert (input logic clk_a, input logic arst_n, input logic d, output logic q);
  logic s_n, r_n;
  rst_sync u_rs (.clk(clk_a), .arst_n(arst_n), .srst_n(s_n));
  assign r_n = s_n | arst_n;
  always_ff @(posedge clk_a or negedge r_n)
    if (!r_n) q <= 1'b0; else q <= d;
endmodule
