module mux4(input wire sel, input wire [3:0] d, output logic [3:0] q);
  always_comb begin
    if (sel) q = d;
    else q = ~d;
  end
endmodule
module top(input wire clk, sel, input wire [3:0] a, b, output wire [5:0] clash, output wire [7:0] split);
  mux4 p(sel, a, clash[3:0]), r(sel, b, clash[5:2]);
  mux4 u(sel, a, split[3:0]), v(sel, b, split[7:4]);
endmodule
