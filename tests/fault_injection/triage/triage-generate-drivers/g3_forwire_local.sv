module top(input logic clk_a, clk_b, clk_c, rst_n, input logic a_in, c_in, output logic out_q);
  logic a_q, c_q, s1, s2;
  always_ff @(posedge clk_a or negedge rst_n) if(!rst_n) a_q<=0; else a_q<=a_in;
  always_ff @(posedge clk_c or negedge rst_n) if(!rst_n) c_q<=0; else c_q<=c_in;
  for (genvar i=0;i<1;i++) begin : g_for wire gw = a_q & c_q; end

  always_ff @(posedge clk_b or negedge rst_n) if(!rst_n) begin s1<=0; s2<=0; end else begin s1<=g_for[0].gw; s2<=s1; end
  assign out_q = s2;
endmodule
