module sub(input logic [3:0] a, input logic [3:0] b, output logic eq);
  assign eq = (a === b);
endmodule
module top(input logic [3:0] a, input logic [3:0] b, output logic eq);
  sub u_sub(.a(a), .b(b), .eq(eq));
endmodule
