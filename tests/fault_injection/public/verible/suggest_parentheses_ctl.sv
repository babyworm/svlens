module leaf(input logic s0, s1, a, b, c, output logic y);
  assign y = s0 ? (s1 ? a : b) : c;
endmodule
module top(input logic s0, s1, a, b, c, output logic y);
  leaf u_leaf(.s0(s0), .s1(s1), .a(a), .b(b), .c(c), .y(y));
endmodule
