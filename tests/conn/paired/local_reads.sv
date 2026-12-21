module top(input logic clk, input logic [7:0] d, output wire [7:0] q, output wire [7:0] t, output wire b, output wire good, output wire u, output wire [7:0] z, output wire [7:0] y);
  wire [7:0] partial, untouched, second, source;
  wire plain;
  assign partial[3:0]=d[3:0];
  assign source[2:0]=d[2:0];
  assign second[7:4]=d[3:0];
  assign q=partial;
  assign t=partial;
  assign b=^source;
  assign good=^second[7:4];
  assign u=plain;
  assign z=untouched;
  assign y=d;
endmodule
