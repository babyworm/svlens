module sub(input logic [3:0] a, input logic [3:0] b, input logic [3:0] m, output logic y);
  assign y = (a & m) == b;
endmodule
module top(input logic [3:0] a, input logic [3:0] b, input logic [3:0] m, output logic y);
  sub u_sub(.a(a), .b(b), .m(m), .y(y));
endmodule
