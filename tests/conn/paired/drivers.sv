module tx(input wire [3:0] v, output wire [3:0] y);
  assign y = v;
endmodule
module txz(input wire [3:0] v, input wire en, output wire [3:0] y);
  assign y = en ? v : 'z;
endmodule
module top(input wire clk, en, input wire [3:0] a,b, output reg [25:0] q);
  wire [3:0] dual, direct;
  wire [5:0] overlap;
  wire [7:0] split;
  tri [3:0] arb;
  tx p(a,dual), r(b,dual);
  tx l(a,overlap[3:0]), h(b,overlap[5:2]);
  tx s(a,split[3:0]), t(b,split[7:4]);
  txz x(a,en,arb), y(b,!en,arb);
  assign direct = a;
  assign direct = b;
  always_ff @(posedge clk) q <= {arb,split,overlap,direct,dual};
endmodule
