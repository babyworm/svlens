module sub(input logic a, input logic b, output logic y, output logic z);
  always_comb y = a & b;
  always_comb z = a | b;
endmodule
module top(input logic a, input logic b, output logic y, output logic z);
  sub u_sub(.a(a), .b(b), .y(y), .z(z));
endmodule
