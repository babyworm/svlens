module sub(input logic a, input logic b, output logic y);
  always_comb y <= a & b;
endmodule
module top(input logic a, input logic b, output logic y);
  sub u_sub(.a(a), .b(b), .y(y));
endmodule
