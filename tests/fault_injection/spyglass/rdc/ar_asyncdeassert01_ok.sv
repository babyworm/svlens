module rst_gen_b(input logic clk_b, rst_n, sw_rst, output logic rst_o_n);
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) rst_o_n <= 1'b0; else rst_o_n <= ~sw_rst;
endmodule
module rst_sync2(input logic clk, rst_in_n, output logic rst_out_n);
  logic s1;
  always_ff @(posedge clk or negedge rst_in_n) if (!rst_in_n) begin s1 <= 1'b0; rst_out_n <= 1'b0; end else begin s1 <= 1'b1; rst_out_n <= s1; end
endmodule
module rst_deassert(input logic clk_a, clk_b, rst_n, sw_rst, d, output logic q);
  logic rb_n, ra_n;
  rst_gen_b u_gen(.clk_b(clk_b), .rst_n(rst_n), .sw_rst(sw_rst), .rst_o_n(rb_n));
  rst_sync2 u_sync(.clk(clk_a), .rst_in_n(rb_n), .rst_out_n(ra_n));
  always_ff @(posedge clk_a or negedge ra_n) if (!ra_n) q <= 1'b0; else q <= d;
endmodule
