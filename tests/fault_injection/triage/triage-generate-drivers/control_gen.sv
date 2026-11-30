module top(input logic clk_a, clk_b, rst_n, input logic a_in, output logic out_q);
  logic a_q, s1, s2;
  always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) a_q<=0; else a_q<=a_in;
  generate if (1) begin : g_blk
    wire g = a_q;
  end endgenerate
  always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) begin s1<=0; s2<=0; end else begin s1<=g_blk.g; s2<=s1; end
  assign out_q = s2;
endmodule
