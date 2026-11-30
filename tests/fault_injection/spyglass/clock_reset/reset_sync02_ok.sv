module rst_sync (input logic clk, input logic arst_n, output logic srst_n);
  logic s1, s2;
  always_ff @(posedge clk or negedge arst_n)
    if (!arst_n) begin s1 <= 1'b0; s2 <= 1'b0; end
    else begin s1 <= 1'b1; s2 <= s1; end
  assign srst_n = s2;
endmodule

module t_rst_wrongdom (input logic clk_a, input logic clk_b, input logic arst_n,
                       input logic d, output logic qa, output logic qb);
  logic ra_n, rb_n;
  rst_sync u_rsa (.clk(clk_a), .arst_n(arst_n), .srst_n(ra_n));
  rst_sync u_rsb (.clk(clk_b), .arst_n(arst_n), .srst_n(rb_n));
  always_ff @(posedge clk_a or negedge ra_n)
    if (!ra_n) qa <= 1'b0; else qa <= d;
  always_ff @(posedge clk_b or negedge rb_n)
    if (!rb_n) qb <= 1'b0; else qb <= d;
endmodule
