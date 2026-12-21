module src(input logic v, output logic y);
  assign y = v;
endmodule
module srcff(input logic clk, v, output logic y);
  always_ff @(posedge clk) y <= v;
endmodule
module top(input logic clk, a,b,en, output logic [13:0] q);
  wire comb, regout, shared, mask;
  wire [2:11] lanes;
  src u0(a,comb), u1(b,comb);
  srcff v0(clk,a,regout), v1(clk,b,regout);
  assign shared = en ? a : 1'bz;
  assign shared = !en ? b : 1'bz;
  assign mask = a & b;
  assign mask = a | b;
  assign lanes = {10{a}};
  assign lanes[2:3] = {b,b};
  assign lanes[9:10] = {b,b};
  always_ff @(posedge clk) q <= {lanes,mask,shared,comb,regout};
endmodule
